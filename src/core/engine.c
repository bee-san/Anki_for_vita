#include "engine.h"

#include <string.h>

#include "add.h"
#include "bearssl.h"
#include "col.h"
#include "errors.h"
#include "jstream.h"
#include "media.h"
#include "port.h"
#include "sqlite3.h"
#include "sync_int.h"
#include "tls.h"

#define PATH_MAX_ 768
#define JSON_MAX (64u * 1024u)          /* docs/interface.md: an inbox file */
#define NOTETYPE_MAX (256u * 1024u)     /* a note type definition */
#define SQLITE_HEAP (7u * 1024u * 1024u)
#define WORK_BYTES ((size_t)6 * 1024 * 1024 + 512 * 1024)
#define ANCHORS_BYTES (256u * 1024u)    /* the roots with a PEM file's extras */
#define CLIENT_MAX 32
#define ID_MAX 64
#define MEDIA_PER_NOTE 32
#define BATCH_HEADROOM (2u * 1024u * 1024u)

static AfvPlatform P;
static AfvSyncStats last_stats;
static char client_string[64];

/* ---------------- paths, files ---------------- */

static void path(char *out, size_t cap, const char *rel)
{
    afv_snprintf(out, cap, "%s/%s", P.root, rel);
}

static void elog(const char *fmt, ...)
{
    char line[200];
    va_list ap;
    if (!P.log)
        return;
    va_start(ap, fmt);
    afv_vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    P.log(P.ud, line);
}

/* A whole file of at most max bytes into a (NUL-terminated). 0, 1 (not there), or < 0. */
static int read_file(AfvArena *a, const char *p, size_t max, char **out, size_t *len)
{
    const AfvSyncFs *fs = P.fs;
    uint64_t size;
    void *fh;
    size_t got = 0;
    char *buf;
    if (fs->size(fs->ud, p, &size))
        return 1;
    if (size > max)
        return AFV_E_TOO_LARGE;
    if (!(buf = (char *)afv_arena_alloc(a, (size_t)size + 1)))
        return AFV_E_OOM;
    if (fs->open(fs->ud, p, 'r', &fh))
        return AFV_E_SYNC_LOCAL;
    while (got < size) {
        int k = fs->read(fs->ud, fh, buf + got, (size_t)size - got);
        if (k <= 0)
            break;
        got += (size_t)k;
    }
    fs->close(fs->ud, fh, 0);
    if (got != size)
        return AFV_E_SYNC_LOCAL;
    buf[got] = '\0';
    *out = buf;
    *len = got;
    return 0;
}

/* docs/interface.md: <name>.tmp written, flushed, closed, renamed, the directory synced. */
static int write_atomic(const char *p, const void *data, size_t len)
{
    const AfvSyncFs *fs = P.fs;
    char tmp[PATH_MAX_ + 8], dir[PATH_MAX_];
    const char *slash = strrchr(p, '/');
    void *fh;
    int rc;
    afv_snprintf(tmp, sizeof(tmp), "%s.tmp", p);
    if ((rc = fs->open(fs->ud, tmp, 'w', &fh)))
        return rc;
    rc = fs->write(fs->ud, fh, data, len);
    {
        int k = fs->close(fs->ud, fh, 1);
        if (!rc)
            rc = k;
    }
    if (!rc)
        rc = fs->remove(fs->ud, p); /* (the Vita's rename does not replace a file) */
    if (!rc)
        rc = fs->rename(fs->ud, tmp, p);
    if (rc) {
        fs->remove(fs->ud, tmp);
        return rc;
    }
    afv_snprintf(dir, sizeof(dir), "%.*s", slash ? (int)(slash - p) : 0, p);
    fs->sync(fs->ud, dir);
    return 0;
}

/* A fixed buffer as a sink */
typedef struct {
    AfvSink sink;
    char *buf;
    size_t len, cap;
} Fixed;

static int fixed_write(void *ud, const void *p, size_t n)
{
    Fixed *f = (Fixed *)ud;
    if (n >= f->cap - f->len)
        return AFV_E_TOO_LARGE;
    memcpy(f->buf + f->len, p, n);
    f->len += n;
    f->buf[f->len] = '\0';
    return 0;
}

static void fixed_init(Fixed *f, char *buf, size_t cap)
{
    memset(f, 0, sizeof(*f));
    f->sink.write = fixed_write;
    f->sink.ud = f;
    f->buf = buf;
    f->cap = cap;
    buf[0] = '\0';
}

/* The value of a string member of a small JSON object: 0, or < 0. */
static int json_str(const char *json, size_t n, const char *key, char *out, size_t cap)
{
    AfvJp p;
    char str[1024];
    afv_jp_init_mem(&p, json, n, str, sizeof(str));
    if (afv_jp_next(&p) != AFV_JP_OBJ)
        return AFV_E_PARSE;
    for (;;) {
        AfvJpTok t = afv_jp_next(&p);
        if (t != AFV_JP_KEY)
            return AFV_E_PARSE;
        if (afv_jp_str_is(&p, key)) {
            if (afv_jp_next(&p) != AFV_JP_STR || p.trunc || p.str_len >= cap)
                return AFV_E_PARSE;
            memcpy(out, p.str, p.str_len + 1);
            memset(str, 0, sizeof(str));
            return 0;
        }
        if (afv_jp_skip(&p))
            return AFV_E_PARSE;
    }
}

static int json_int(const char *json, size_t n, const char *key, int64_t *out)
{
    AfvJp p;
    char str[1024];
    afv_jp_init_mem(&p, json, n, str, sizeof(str));
    if (afv_jp_next(&p) != AFV_JP_OBJ)
        return AFV_E_PARSE;
    for (;;) {
        AfvJpTok t = afv_jp_next(&p);
        if (t != AFV_JP_KEY)
            return AFV_E_PARSE;
        if (afv_jp_str_is(&p, key))
            return afv_jp_next(&p) == AFV_JP_NUM && !afv_jp_int(&p, out) ? 0 : AFV_E_PARSE;
        if (afv_jp_skip(&p))
            return AFV_E_PARSE;
    }
}

/* ---------------- interface.json, status.json ---------------- */

int afv_engine_start(const AfvPlatform *p)
{
    char buf[256], dir[PATH_MAX_];
    Fixed f;
    P = *p;
    afv_snprintf(client_string, sizeof(client_string), "anki-for-vita,%s,%s", AFV_APP_VERSION, P.platform);
    P.fs->mkdir(P.fs->ud, P.root);
    path(dir, sizeof(dir), AFV_PRIVATE);
    P.fs->mkdir(P.fs->ud, dir);
    fixed_init(&f, buf, sizeof(buf));
    afv_sink_puts(&f.sink, "{\"v\":1,\"app\":\"" AFV_APP_NAME "\",\"app_version\":\"" AFV_APP_VERSION
                           "\",\"interface\":1}\n");
    path(dir, sizeof(dir), "interface.json");
    return write_atomic(dir, buf, f.len);
}

static int64_t now_s(void)
{
    return P.net->unix_time(P.net->ud);
}

/* The host name of an endpoint, for status.json (never a user name, a path or a key). */
static void host_of(const char *endpoint, char *out, size_t cap)
{
    const char *p = strstr(endpoint, "://");
    size_t n = 0;
    p = p ? p + 3 : endpoint;
    while (p[n] && p[n] != '/' && p[n] != ':' && p[n] != '@' && n + 1 < cap)
        n++;
    memcpy(out, p, n);
    out[n] = '\0';
}

static int64_t status_last_sync(AfvArena *a)
{
    char p[PATH_MAX_], *json;
    size_t mark = afv_arena_mark(a), len;
    int64_t v = 0;
    path(p, sizeof(p), "status.json");
    if (!read_file(a, p, 4096, &json, &len))
        json_int(json, len, "last_sync", &v);
    afv_arena_release(a, mark);
    return v;
}

static void write_status(int signed_in, const char *endpoint, int64_t last_sync, const char *result, int pending)
{
    char buf[512], host[AFV_ENDPOINT_MAX], p[PATH_MAX_];
    Fixed f;
    fixed_init(&f, buf, sizeof(buf));
    host_of(endpoint ? endpoint : "", host, sizeof(host));
    afv_sink_puts(&f.sink, signed_in ? "{\"v\":1,\"signed_in\":true,\"server\":" : "{\"v\":1,\"signed_in\":false,\"server\":");
    afv_sink_jstr(&f.sink, host, strlen(host));
    afv_sink_puts(&f.sink, ",\"last_sync\":");
    afv_sink_i64(&f.sink, last_sync);
    afv_sink_puts(&f.sink, ",\"last_result\":\"");
    afv_sink_puts(&f.sink, result);
    afv_sink_puts(&f.sink, "\",\"pending\":");
    afv_sink_i64(&f.sink, pending);
    afv_sink_puts(&f.sink, "}\n");
    path(p, sizeof(p), "status.json");
    if (!f.sink.err)
        write_atomic(p, buf, f.len);
}

/* ---------------- the account ---------------- */

typedef struct {
    char endpoint[AFV_ENDPOINT_MAX], user[AFV_USER_MAX], hkey[AFV_SYNC_HKEY_MAX];
} Account;

static void wipe(volatile void *p, size_t n)
{
    volatile uint8_t *b = (volatile uint8_t *)p;
    while (n--)
        *b++ = 0;
}

static int account_read(Account *acc)
{
    char p[PATH_MAX_], buf[2048];
    const AfvSyncFs *fs = P.fs;
    void *fh;
    uint64_t size;
    int got = 0, rc;
    memset(acc, 0, sizeof(*acc));
    path(p, sizeof(p), AFV_ACCOUNT);
    if (fs->size(fs->ud, p, &size))
        return 1; /* signed out */
    if (size >= sizeof(buf) || fs->open(fs->ud, p, 'r', &fh))
        return AFV_E_SYNC_LOCAL;
    while ((uint64_t)got < size) {
        int k = fs->read(fs->ud, fh, buf + got, sizeof(buf) - 1 - (size_t)got);
        if (k <= 0)
            break;
        got += k;
    }
    fs->close(fs->ud, fh, 0);
    buf[got] = '\0';
    rc = (uint64_t)got != size || json_str(buf, (size_t)got, "hkey", acc->hkey, sizeof(acc->hkey)) ||
         json_str(buf, (size_t)got, "endpoint", acc->endpoint, sizeof(acc->endpoint)) ||
         json_str(buf, (size_t)got, "user", acc->user, sizeof(acc->user)) || !acc->hkey[0]
             ? AFV_E_SYNC_LOCAL
             : 0;
    wipe(buf, sizeof(buf));
    return rc;
}

static int account_write(const Account *acc)
{
    char buf[1024], p[PATH_MAX_];
    Fixed f;
    int rc;
    fixed_init(&f, buf, sizeof(buf));
    afv_sink_puts(&f.sink, "{\"v\":1,\"endpoint\":");
    afv_sink_jstr(&f.sink, acc->endpoint, strlen(acc->endpoint));
    afv_sink_puts(&f.sink, ",\"user\":");
    afv_sink_jstr(&f.sink, acc->user, strlen(acc->user));
    afv_sink_puts(&f.sink, ",\"hkey\":");
    afv_sink_jstr(&f.sink, acc->hkey, strlen(acc->hkey));
    afv_sink_puts(&f.sink, "}\n");
    path(p, sizeof(p), AFV_ACCOUNT);
    rc = f.sink.err ? f.sink.err : write_atomic(p, buf, f.len);
    wipe(buf, sizeof(buf));
    return rc;
}

int afv_sync_account_load(AfvSyncAccount *a)
{
    Account acc;
    int rc = account_read(&acc);
    memset(a, 0, sizeof(*a));
    if (rc < 0)
        return rc;
    if (rc == 0) {
        a->signed_in = 1;
        memcpy(a->endpoint, acc.endpoint, sizeof(a->endpoint));
        memcpy(a->user, acc.user, sizeof(a->user));
    }
    wipe(&acc, sizeof(acc));
    {
        static uint8_t scratch[8192];
        AfvArena tmp;
        afv_arena_init(&tmp, scratch, sizeof(scratch));
        a->last_sync = status_last_sync(&tmp);
    }
    return 0;
}

int afv_sync_sign_out(void)
{
    char p[PATH_MAX_], tmp[PATH_MAX_ + 8];
    int rc;
    path(p, sizeof(p), AFV_ACCOUNT);
    afv_snprintf(tmp, sizeof(tmp), "%s.tmp", p);
    rc = P.fs->remove(P.fs->ud, p);
    if (!rc)
        rc = P.fs->remove(P.fs->ud, tmp);
    if (!rc) {
        static uint8_t scratch[8192];
        AfvArena t;
        afv_arena_init(&t, scratch, sizeof(scratch));
        write_status(0, "", status_last_sync(&t), "ok", 0);
        elog("account: signed out");
    }
    return rc;
}

/* ---------------- the engine's memory, carved from the caller's arena ---------------- */

typedef struct {
    AfvSync *s;
    AfvArena work;
    uint8_t *heap;
} Mem;

size_t afv_sync_arena_bytes(void)
{
    return SQLITE_HEAP + sizeof(AfvSync) + AFV_TLS_IOBUF + ANCHORS_BYTES + WORK_BYTES + 4 * 64;
}

static void *carve(AfvArena *a, size_t n)
{
    size_t at = (afv_arena_mark(a) + 63u) & ~(size_t)63u;
    if (at > a->size || n > a->size - at)
        return NULL;
    a->used = at;
    return afv_arena_alloc(a, n);
}

static int mem_init(AfvArena *a, Mem *m, const AfvSyncUi *ui)
{
    char p[PATH_MAX_];
    char *pem = NULL;
    size_t pem_len = 0;
    AfvArena anchors;
    uint8_t *anchors_mem, *tls_buf, *work;
    int extra = 0, rc;
    memset(m, 0, sizeof(*m));
    if (afv_arena_free(a) < afv_sync_arena_bytes())
        return AFV_E_OOM;
    m->heap = (uint8_t *)carve(a, SQLITE_HEAP);
    m->s = (AfvSync *)carve(a, sizeof(AfvSync));
    tls_buf = (uint8_t *)carve(a, AFV_TLS_IOBUF);
    anchors_mem = (uint8_t *)carve(a, ANCHORS_BYTES);
    work = (uint8_t *)carve(a, WORK_BYTES);
    if (!m->heap || !m->s || !tls_buf || !anchors_mem || !work)
        return AFV_E_OOM;
    memset(m->s, 0, sizeof(*m->s));
    afv_arena_init(&m->work, work, WORK_BYTES);
    afv_arena_init(&anchors, anchors_mem, ANCHORS_BYTES);
    /* SQLite on its block for this call */
    sqlite3_shutdown();
    if ((rc = afv_col_global_init(m->heap, SQLITE_HEAP)))
        return rc;
    m->s->client = client_string;
    m->s->net = P.net;
    m->s->fs = P.fs;
    m->s->allow_http = P.allow_http;
    m->s->log = P.log; /* the engine's lines to the platform's log, its progress to the ui */
    m->s->log_ud = P.ud;
    m->s->a = &m->work;
    m->s->tls_buf = tls_buf;
    if (ui) {
        m->s->ud = ui->ud;
        m->s->progress = ui->progress;
        m->s->stopped = ui->stopped;
    }
    path(p, sizeof(p), AFV_EXTRA_ROOTS);
    if ((rc = read_file(&anchors, p, AFV_TLS_PEM_MAX, &pem, &pem_len)) < 0) {
        elog("tls: %s could not be read", AFV_EXTRA_ROOTS);
        return rc;
    }
    if (rc == 1)
        pem = NULL, pem_len = 0;
    if ((rc = afv_tls_anchors(&anchors, pem, pem_len, &m->s->anchors, &m->s->n_anchors, &extra))) {
        afv_sync_say(m->s, "The extra roots file holds something that is not a CA certificate.");
        return AFV_E_TLS;
    }
    if (extra)
        elog("tls: %d extra root(s) from %s", extra, AFV_EXTRA_ROOTS);
    return 0;
}

static void mem_end(Mem *m)
{
    if (m->s) {
        int64_t used;
        afv_sync_disconnect(m->s);
        afv_col_heap(&used, &last_stats.sqlite_heap_peak, 0);
        last_stats.work_arena_peak = m->work.peak;
        last_stats.zstd_workspace_peak = m->s->zstd_workspace_peak;
        last_stats.sent_bytes = m->s->sent_bytes;
        last_stats.recv_bytes = m->s->recv_bytes;
        last_stats.requests = m->s->requests;
        last_stats.arena_total = afv_sync_arena_bytes();
        wipe(m->s->hkey, sizeof(m->s->hkey));
    }
    sqlite3_shutdown();
}

void afv_sync_stats(AfvSyncStats *st)
{
    *st = last_stats;
}

/* ---------------- sign-in ---------------- */

int afv_sync_sign_in(AfvArena *a, const char *endpoint, const char *user, const char *password, const AfvSyncUi *ui,
                     char *msg, size_t cap)
{
    size_t mark = afv_arena_mark(a);
    Account acc;
    Mem m;
    int rc;
    msg[0] = '\0';
    if (!user || !*user || strlen(user) >= AFV_USER_MAX || !password || !*password) {
        afv_snprintf(msg, cap, "Enter the user name and the password.");
        return AFV_E_SYNC_AUTH;
    }
    if ((rc = mem_init(a, &m, ui)) == 0) {
        rc = afv_sync_set_endpoint(m.s, endpoint && *endpoint ? endpoint : AFV_ANKIWEB);
        if (!rc)
            rc = afv_sync_login(m.s, user, password);
        if (!rc) {
            memset(&acc, 0, sizeof(acc));
            memcpy(acc.endpoint, m.s->endpoint, sizeof(acc.endpoint));
            afv_snprintf(acc.user, sizeof(acc.user), "%s", user);
            memcpy(acc.hkey, m.s->hkey, sizeof(acc.hkey));
            if ((rc = account_write(&acc)))
                afv_sync_say(m.s, "Signed in, but the key could not be saved (memory card?).");
            wipe(&acc, sizeof(acc));
        }
        if (rc)
            afv_snprintf(msg, cap, "%s", m.s->msg[0] ? m.s->msg : "The sign-in failed.");
        else
            afv_snprintf(msg, cap, "Signed in.");
        if (!rc) {
            static uint8_t scratch[8192];
            AfvArena t;
            afv_arena_init(&t, scratch, sizeof(scratch));
            write_status(1, m.s->endpoint, status_last_sync(&t), "ok", 0);
        }
    } else {
        afv_snprintf(msg, cap, "%s", rc == AFV_E_TLS ? "The extra roots file is not valid." : "Not enough memory.");
    }
    mem_end(&m);
    afv_arena_release(a, mark);
    return rc;
}

/* ---------------- the inbox (docs/interface.md) ---------------- */

typedef struct {
    char client[CLIENT_MAX + 1], id[ID_MAX + 1];
    char guid[40];
    char *json;               /* the file, in the batch's arena */
    AfvAddNote note;
    char *definition;         /* the note type file's name, or NULL */
    char *media[MEDIA_PER_NOTE];
    int n_media;
    int rejected;
    char message[96];
} Inbox;

static int valid_client(const char *s)
{
    size_t n = strlen(s);
    if (!n || n > CLIENT_MAX)
        return 0;
    for (size_t i = 0; i < n; i++)
        if (!((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= '0' && s[i] <= '9') || s[i] == '_' || s[i] == '-'))
            return 0;
    return 1;
}

static int valid_id(const char *s, size_t n)
{
    if (!n || n > ID_MAX)
        return 0;
    for (size_t i = 0; i < n; i++)
        if (!((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= '0' && s[i] <= '9') ||
              s[i] == '_' || s[i] == '-'))
            return 0;
    return 1;
}

static int valid_media_name(const char *s)
{
    size_t n = strlen(s);
    if (!n || n > 120 || !strcmp(s, ".") || !strcmp(s, ".."))
        return 0;
    for (size_t i = 0; i < n; i++)
        if ((unsigned char)s[i] < 0x20 || s[i] == 0x7F || strchr("/\\:", s[i]))
            return 0;
    return 1;
}

static char *dup_str(AfvArena *a, const AfvJp *p)
{
    return afv_arena_strndup(a, p->str, p->str_len);
}

/* An inbox file into in (its strings in a): 0, or the reason it is rejected in in->message. */
static int parse_note(AfvArena *a, Inbox *in, const char *json, size_t n)
{
    AfvJp p;
    char *str = (char *)afv_arena_alloc(a, n + 64);
    AfvAddField *fields = (AfvAddField *)afv_arena_alloc(a, sizeof(AfvAddField) * AFV_ADD_FIELDS_MAX);
    AfvSink tags;
    AfvArenaSink tagbuf;
    int v = 0, seen_id = 0;
    (void)tags;
    if (!str || !fields)
        return AFV_E_OOM;
    in->note.fields = fields;
    in->note.created = 0;
    afv_jp_init_mem(&p, json, n, str, n + 64);
    if (afv_jp_next(&p) != AFV_JP_OBJ)
        goto bad;
    for (;;) {
        AfvJpTok t = afv_jp_next(&p);
        if (t == AFV_JP_OBJ_END)
            break;
        if (t != AFV_JP_KEY)
            goto bad;
        if (afv_jp_str_is(&p, "v")) {
            int64_t x;
            if (afv_jp_next(&p) != AFV_JP_NUM || afv_jp_int(&p, &x))
                goto bad;
            v = (int)x;
        } else if (afv_jp_str_is(&p, "id")) {
            if (afv_jp_next(&p) != AFV_JP_STR || strcmp(p.str, in->id))
                goto bad;
            seen_id = 1;
        } else if (afv_jp_str_is(&p, "guid")) {
            if (afv_jp_next(&p) != AFV_JP_STR || p.str_len > 32 || !p.str_len)
                goto bad;
            memcpy(in->guid, p.str, p.str_len + 1);
        } else if (afv_jp_str_is(&p, "notetype")) {
            if (afv_jp_next(&p) != AFV_JP_OBJ)
                goto bad;
            for (;;) {
                t = afv_jp_next(&p);
                if (t == AFV_JP_OBJ_END)
                    break;
                if (t != AFV_JP_KEY)
                    goto bad;
                if (afv_jp_str_is(&p, "name")) {
                    if (afv_jp_next(&p) != AFV_JP_STR || !(in->note.notetype_name = dup_str(a, &p)))
                        goto bad;
                } else if (afv_jp_str_is(&p, "id")) {
                    if (afv_jp_next(&p) != AFV_JP_NUM || afv_jp_int(&p, &in->note.notetype_id))
                        goto bad;
                } else if (afv_jp_str_is(&p, "definition")) {
                    if (afv_jp_next(&p) != AFV_JP_STR || !valid_media_name(p.str) || !(in->definition = dup_str(a, &p)))
                        goto bad;
                } else if (afv_jp_skip(&p)) {
                    goto bad;
                }
            }
        } else if (afv_jp_str_is(&p, "deck")) {
            if (afv_jp_next(&p) != AFV_JP_STR || !p.str_len || !(in->note.deck = dup_str(a, &p)))
                goto bad;
        } else if (afv_jp_str_is(&p, "fields")) {
            if (afv_jp_next(&p) != AFV_JP_OBJ)
                goto bad;
            for (;;) {
                t = afv_jp_next(&p);
                if (t == AFV_JP_OBJ_END)
                    break;
                if (t != AFV_JP_KEY || in->note.n_fields >= AFV_ADD_FIELDS_MAX)
                    goto bad;
                fields[in->note.n_fields].name = dup_str(a, &p);
                if (afv_jp_next(&p) != AFV_JP_STR || !fields[in->note.n_fields].name ||
                    !(fields[in->note.n_fields].value = dup_str(a, &p)))
                    goto bad;
                in->note.n_fields++;
            }
        } else if (afv_jp_str_is(&p, "tags")) {
            int more;
            if (afv_jp_next(&p) != AFV_JP_ARR)
                goto bad;
            afv_arena_sink_init(&tagbuf, a, 4096);
            while ((more = afv_jp_array_next(&p)) == 1) {
                if (afv_jp_next(&p) != AFV_JP_STR || !p.str_len || strpbrk(p.str, " \t\r\n"))
                    goto bad;
                if (tagbuf.len)
                    afv_sink_put(&tagbuf.sink, " ", 1);
                afv_sink_put(&tagbuf.sink, p.str, p.str_len);
            }
            afv_sink_put(&tagbuf.sink, "", 1);
            if (more < 0 || tagbuf.sink.err)
                goto bad;
            in->note.tags = (const char *)tagbuf.data;
        } else if (afv_jp_str_is(&p, "media")) {
            int more;
            if (afv_jp_next(&p) != AFV_JP_ARR)
                goto bad;
            while ((more = afv_jp_array_next(&p)) == 1) {
                if (afv_jp_next(&p) != AFV_JP_STR || !valid_media_name(p.str) || in->n_media >= MEDIA_PER_NOTE ||
                    !(in->media[in->n_media++] = dup_str(a, &p)))
                    goto bad;
            }
            if (more < 0)
                goto bad;
        } else if (afv_jp_str_is(&p, "created")) {
            if (afv_jp_next(&p) != AFV_JP_NUM || afv_jp_int(&p, &in->note.created))
                goto bad;
        } else if (afv_jp_str_is(&p, "duplicate_check")) {
            if ((t = afv_jp_next(&p)) == AFV_JP_NULL)
                continue;
            if (t != AFV_JP_OBJ)
                goto bad;
            for (;;) {
                t = afv_jp_next(&p);
                if (t == AFV_JP_OBJ_END)
                    break;
                if (t != AFV_JP_KEY)
                    goto bad;
                if (afv_jp_str_is(&p, "fields")) {
                    int more;
                    if (afv_jp_next(&p) != AFV_JP_ARR)
                        goto bad;
                    while ((more = afv_jp_array_next(&p)) == 1) {
                        if (afv_jp_next(&p) != AFV_JP_STR || in->note.n_dup >= 4 ||
                            !(in->note.dup_fields[in->note.n_dup++] = dup_str(a, &p)))
                            goto bad;
                    }
                    if (more < 0)
                        goto bad;
                } else if (afv_jp_skip(&p)) {
                    goto bad;
                }
            }
        } else if (afv_jp_skip(&p)) { /* (a later version's key: ignored) */
            goto bad;
        }
    }
    if (afv_jp_next(&p) != AFV_JP_EOF || v != 1 || !seen_id || !in->note.deck ||
        (!in->note.notetype_name && !in->note.notetype_id))
        goto bad;
    if (!in->note.tags)
        in->note.tags = "";
    if (!in->guid[0])
        afv_add_derive_guid(in->client, in->id, in->guid);
    in->note.guid = in->guid;
    return 0;
bad:
    in->rejected = 1;
    afv_snprintf(in->message, sizeof(in->message), "the note file is not a valid version-1 note");
    return 0;
}

/* outbox/<client>/<id>.json */
static int write_result(const Inbox *in, const char *status, int synced, int64_t nid, const char *message)
{
    char buf[512], p[PATH_MAX_ + 80], dir[PATH_MAX_];
    Fixed f;
    afv_snprintf(dir, sizeof(dir), "%s/outbox/%s", P.root, in->client);
    path(p, sizeof(p), "outbox");
    P.fs->mkdir(P.fs->ud, p);
    P.fs->mkdir(P.fs->ud, dir);
    fixed_init(&f, buf, sizeof(buf));
    afv_sink_puts(&f.sink, "{\"v\":1,\"id\":");
    afv_sink_jstr(&f.sink, in->id, strlen(in->id));
    afv_sink_puts(&f.sink, ",\"status\":\"");
    afv_sink_puts(&f.sink, status);
    afv_sink_puts(&f.sink, synced ? "\",\"synced\":true,\"note_id\":" : "\",\"synced\":false,\"note_id\":");
    afv_sink_i64(&f.sink, nid);
    afv_sink_puts(&f.sink, ",\"time\":");
    afv_sink_i64(&f.sink, now_s());
    afv_sink_puts(&f.sink, ",\"message\":");
    afv_sink_jstr(&f.sink, message ? message : "", message ? strlen(message) : 0);
    afv_sink_puts(&f.sink, "}\n");
    if (f.sink.err)
        return f.sink.err;
    afv_snprintf(p, sizeof(p), "%s/%s.json", dir, in->id);
    return write_atomic(p, buf, f.len);
}

/* A media file into private/media (its SHA-1 computed on the way) and the media state. */
static int copy_media(AfvArena *a, AfvMedia *md, const char *client, const char *name)
{
    const AfvSyncFs *fs = P.fs;
    char from[PATH_MAX_], to[PATH_MAX_];
    size_t mark = afv_arena_mark(a);
    uint8_t *buf = (uint8_t *)afv_arena_alloc(a, 65536), d[20];
    br_sha1_context h;
    void *in, *out;
    uint64_t size;
    int rc = 0, k;
    if (!buf)
        return AFV_E_OOM;
    afv_snprintf(from, sizeof(from), "%s/inbox/%s/media/%s", P.root, client, name);
    afv_snprintf(to, sizeof(to), "%s/%s/%s", P.root, AFV_MEDIA_DIR, name);
    if (fs->size(fs->ud, from, &size) || !size || size > AFV_MEDIA_FILE_MAX) {
        afv_arena_release(a, mark);
        return AFV_E_PARSE; /* missing, empty or too large */
    }
    if ((rc = fs->open(fs->ud, from, 'r', &in))) {
        afv_arena_release(a, mark);
        return rc;
    }
    fs->remove(fs->ud, to);
    if ((rc = fs->open(fs->ud, to, 'w', &out))) {
        fs->close(fs->ud, in, 0);
        afv_arena_release(a, mark);
        return rc;
    }
    br_sha1_init(&h);
    while ((k = fs->read(fs->ud, in, buf, 65536)) > 0 && !rc) {
        br_sha1_update(&h, buf, (size_t)k);
        rc = fs->write(fs->ud, out, buf, (size_t)k);
    }
    if (k < 0)
        rc = AFV_E_SYNC_LOCAL;
    fs->close(fs->ud, in, 0);
    {
        int c = fs->close(fs->ud, out, 1);
        if (!rc)
            rc = c;
    }
    br_sha1_out(&h, d);
    if (!rc)
        rc = afv_media_add_local(md, name, d);
    afv_arena_release(a, mark);
    return rc;
}

typedef struct {
    AfvArena *a;
    AfvCol *col;
    AfvMedia *md;
    AfvSyncResult *r;
    const char *client;
    Inbox *batch;
    int n, cap;
    int pending;
    int rc;
} Scan;

static int flush_batch(Scan *sc)
{
    AfvAddNote notes[AFV_ADD_BATCH_MAX];
    static AfvAddResult res[AFV_ADD_BATCH_MAX];
    size_t mark = afv_arena_mark(sc->a);
    int k = 0, rc;
    int map[AFV_ADD_BATCH_MAX];
    if (!sc->n)
        return 0;
    /* each distinct definition file read once (only a note that needs it uses it) */
    for (int i = 0; i < sc->n; i++) {
        Inbox *in = &sc->batch[i];
        if (in->rejected)
            continue;
        for (int m = 0; m < in->n_media; m++) {
            char from[PATH_MAX_];
            uint64_t size;
            afv_snprintf(from, sizeof(from), "%s/inbox/%s/media/%s", P.root, in->client, in->media[m]);
            if (P.fs->size(P.fs->ud, from, &size) || !size || size > AFV_MEDIA_FILE_MAX) {
                in->rejected = 1;
                afv_snprintf(in->message, sizeof(in->message), "a media file of the note is missing, empty or too large");
            }
        }
        if (!in->rejected && in->definition) {
            char p[PATH_MAX_], *json;
            size_t len;
            int found = 0;
            for (int j = 0; j < i && !found; j++)
                if (sc->batch[j].definition && sc->batch[j].note.notetype_json &&
                    !strcmp(sc->batch[j].definition, in->definition) && !strcmp(sc->batch[j].client, in->client)) {
                    in->note.notetype_json = sc->batch[j].note.notetype_json;
                    in->note.notetype_json_len = sc->batch[j].note.notetype_json_len;
                    found = 1;
                }
            afv_snprintf(p, sizeof(p), "%s/inbox/%s/notetypes/%s", P.root, in->client, in->definition);
            if (!found && !read_file(sc->a, p, NOTETYPE_MAX, &json, &len)) {
                in->note.notetype_json = json;
                in->note.notetype_json_len = len;
            }
        }
        if (in->rejected)
            continue;
        notes[k] = in->note;
        map[k++] = i;
    }
    rc = afv_add_notes(sc->col, sc->a, notes, k, now_s(), res);
    for (int j = 0; j < sc->n && !rc; j++) {
        Inbox *in = &sc->batch[j];
        if (in->rejected) {
            sc->r->notes_rejected++;
            if (!(rc = write_result(in, "rejected", 0, 0, in->message))) {
                char p[PATH_MAX_];
                afv_snprintf(p, sizeof(p), "%s/inbox/%s/%s.json", P.root, in->client, in->id);
                P.fs->remove(P.fs->ud, p); /* final: the client hands it in again under a new id */
            }
        }
    }
    for (int i = 0; i < k && !rc; i++) {
        Inbox *in = &sc->batch[map[i]];
        const AfvAddResult *x = &res[i];
        char p[PATH_MAX_];
        afv_snprintf(p, sizeof(p), "%s/inbox/%s/%s.json", P.root, in->client, in->id);
        if (x->result == AFV_ADD_ADDED || x->result == AFV_ADD_PRESENT) {
            for (int m = 0; m < in->n_media && !rc; m++) /* (again for one present: a copy may have failed) */
                rc = copy_media(sc->a, sc->md, in->client, in->media[m]);
            if (rc == AFV_E_PARSE)
                rc = 0; /* (a media file that went meanwhile: the note stays) */
            if (!rc)
                rc = write_result(in, x->result == AFV_ADD_ADDED ? "added" : "exists", 0, x->nid, "");
            if (x->result == AFV_ADD_ADDED)
                sc->r->notes_added++;
            else
                sc->r->notes_present++;
            sc->pending++;
        } else if (x->result == AFV_ADD_DUPLICATE) {
            sc->r->notes_duplicate++;
            if (!(rc = write_result(in, "duplicate", 0, x->nid, "")))
                P.fs->remove(P.fs->ud, p);
        } else {
            sc->r->notes_rejected++;
            if (!(rc = write_result(in, "rejected", 0, 0, x->message[0] ? x->message : "not added")))
                P.fs->remove(P.fs->ud, p);
        }
    }
    sc->n = 0;
    afv_arena_release(sc->a, mark);
    return rc;
}

static int scan_note(void *ctx, const char *name, int is_dir)
{
    Scan *sc = (Scan *)ctx;
    size_t len = strlen(name);
    Inbox *in;
    char p[PATH_MAX_], *json;
    size_t n;
    int rc;
    if (is_dir || len < 6 || strcmp(name + len - 5, ".json") || !valid_id(name, len - 5))
        return 0; /* (a .tmp, the media and notetypes directories, anything else) */
    if (sc->n == sc->cap || afv_arena_free(sc->a) < BATCH_HEADROOM + JSON_MAX * 2)
        if ((sc->rc = flush_batch(sc)))
            return sc->rc;
    in = &sc->batch[sc->n];
    memset(in, 0, sizeof(*in));
    afv_snprintf(in->client, sizeof(in->client), "%s", sc->client);
    memcpy(in->id, name, len - 5);
    in->id[len - 5] = '\0';
    afv_snprintf(p, sizeof(p), "%s/inbox/%s/%s", P.root, sc->client, name);
    rc = read_file(sc->a, p, JSON_MAX, &json, &n);
    if (rc == 1)
        return 0;
    if (rc) {
        in->rejected = 1;
        afv_snprintf(in->message, sizeof(in->message), "the note file is over 64 KiB or unreadable");
    } else if ((rc = parse_note(sc->a, in, json, n))) {
        return sc->rc = rc;
    }
    sc->n++;
    return 0;
}

typedef struct {
    Scan *sc;
} Clients;

static int scan_client(void *ctx, const char *name, int is_dir)
{
    Scan *sc = (Scan *)ctx;
    char dir[PATH_MAX_];
    int rc;
    if (!is_dir || !valid_client(name))
        return 0;
    sc->client = name;
    afv_snprintf(dir, sizeof(dir), "%s/inbox/%s", P.root, name);
    rc = P.fs->list(P.fs->ud, dir, scan_note, sc);
    if (!rc && !sc->rc)
        rc = flush_batch(sc);
    return rc ? rc : sc->rc;
}

static int inbox_add(AfvArena *a, AfvCol *col, AfvMedia *md, AfvSyncResult *r, int *pending)
{
    size_t mark = afv_arena_mark(a);
    Scan sc;
    char dir[PATH_MAX_];
    int rc;
    memset(&sc, 0, sizeof(sc));
    sc.a = a;
    sc.col = col;
    sc.md = md;
    sc.r = r;
    sc.cap = 256;
    if (!(sc.batch = (Inbox *)afv_arena_alloc(a, sizeof(Inbox) * (size_t)sc.cap)))
        return AFV_E_OOM;
    path(dir, sizeof(dir), "inbox");
    rc = P.fs->list(P.fs->ud, dir, scan_client, &sc);
    *pending = sc.pending;
    afv_arena_release(a, mark);
    if (r->notes_added + r->notes_present + r->notes_duplicate + r->notes_rejected)
        elog("inbox: %d added, %d already there, %d duplicates, %d rejected", r->notes_added, r->notes_present,
             r->notes_duplicate, r->notes_rejected);
    return rc;
}

/* After a sync the server took: every inbox note whose result is added or exists is final. */
typedef struct {
    AfvArena *a;
    const char *client;
    int done;
} Final;

static int final_note(void *ctx, const char *name, int is_dir)
{
    Final *f = (Final *)ctx;
    size_t len = strlen(name), mark = afv_arena_mark(f->a);
    char p[PATH_MAX_], *json, status[16] = "";
    size_t n;
    int64_t nid = 0;
    Inbox in;
    if (is_dir || len < 6 || strcmp(name + len - 5, ".json") || !valid_id(name, len - 5))
        return 0;
    memset(&in, 0, sizeof(in));
    afv_snprintf(in.client, sizeof(in.client), "%s", f->client);
    memcpy(in.id, name, len - 5);
    in.id[len - 5] = '\0';
    afv_snprintf(p, sizeof(p), "%s/outbox/%s/%s.json", P.root, f->client, in.id);
    if (read_file(f->a, p, 4096, &json, &n) || json_str(json, n, "status", status, sizeof(status)) ||
        (strcmp(status, "added") && strcmp(status, "exists"))) {
        afv_arena_release(f->a, mark);
        return 0; /* (not handed in yet: the next sync's) */
    }
    json_int(json, n, "note_id", &nid);
    if (!write_result(&in, status, 1, nid, "")) {
        /* the note's file goes, then its media (a client writes media before notes, so the
         * media of a note handed in meanwhile stay: only names no other note lists are removed) */
        char *note_json;
        size_t nl;
        afv_snprintf(p, sizeof(p), "%s/inbox/%s/%s", P.root, f->client, name);
        if (!read_file(f->a, p, JSON_MAX, &note_json, &nl)) {
            Inbox parsed;
            memset(&parsed, 0, sizeof(parsed));
            memcpy(parsed.client, in.client, sizeof(in.client));
            memcpy(parsed.id, in.id, sizeof(in.id));
            P.fs->remove(P.fs->ud, p);
            if (!parse_note(f->a, &parsed, note_json, nl))
                for (int m = 0; m < parsed.n_media; m++) {
                    char mp[PATH_MAX_];
                    afv_snprintf(mp, sizeof(mp), "%s/inbox/%s/media/%s", P.root, f->client, parsed.media[m]);
                    P.fs->remove(P.fs->ud, mp); /* (the app's copy is in private/media) */
                }
        }
        f->done++;
    }
    afv_arena_release(f->a, mark);
    return 0;
}

static int final_client(void *ctx, const char *name, int is_dir)
{
    Final *f = (Final *)ctx;
    char dir[PATH_MAX_];
    if (!is_dir || !valid_client(name))
        return 0;
    f->client = name;
    afv_snprintf(dir, sizeof(dir), "%s/inbox/%s", P.root, name);
    return P.fs->list(P.fs->ud, dir, final_note, f);
}

static int inbox_finalize(AfvArena *a, int *done)
{
    Final f = {a, NULL, 0};
    char dir[PATH_MAX_];
    int rc;
    path(dir, sizeof(dir), "inbox");
    rc = P.fs->list(P.fs->ud, dir, final_client, &f);
    *done = f.done;
    if (f.done)
        elog("inbox: %d notes final (the server has them)", f.done);
    return rc;
}

/* ---------------- one sync ---------------- */

static const char *result_name(int rc, int outcome)
{
    if (rc == AFV_E_CANCELLED)
        return "cancelled";
    if (rc)
        return "error";
    return outcome == AFV_SYNC_FULL_REQUIRED ? "full_sync_needed" : "ok";
}

int afv_sync_run(AfvArena *a, int mode, const AfvSyncUi *ui, AfvSyncResult *r)
{
    size_t mark = afv_arena_mark(a);
    char col_path[PATH_MAX_], media_db[PATH_MAX_], media_dir[PATH_MAX_];
    Account acc;
    Mem m;
    AfvCol col;
    AfvMedia md;
    AfvColMeta local;
    AfvSyncState st;
    uint64_t size;
    int rc, opened = 0, media_open = 0, pending = 0, synced = 0;
    int64_t last_sync;
    memset(r, 0, sizeof(*r));
    r->index_keys = -1;
    if ((rc = account_read(&acc))) {
        afv_snprintf(r->message, sizeof(r->message), rc > 0 ? "Sign in first." : "The account file is damaged: sign out and in again.");
        return r->rc = AFV_E_SYNC_AUTH;
    }
    path(col_path, sizeof(col_path), AFV_COLLECTION);
    path(media_db, sizeof(media_db), AFV_MEDIA_DB);
    path(media_dir, sizeof(media_dir), AFV_MEDIA_DIR);
    P.fs->mkdir(P.fs->ud, media_dir);
    if ((rc = mem_init(a, &m, ui))) {
        wipe(&acc, sizeof(acc));
        afv_snprintf(r->message, sizeof(r->message), "%s", m.s && m.s->msg[0] ? m.s->msg : "Not enough memory to sync.");
        mem_end(&m);
        afv_arena_release(a, mark);
        return r->rc = rc;
    }
    memcpy(m.s->hkey, acc.hkey, sizeof(m.s->hkey));
    rc = afv_sync_set_endpoint(m.s, acc.endpoint);
    last_sync = status_last_sync(&m.work);
    if (!rc)
        rc = afv_sync_recover(P.fs, col_path);
    if (!rc && !(rc = afv_media_open(&md, media_db, media_dir)))
        media_open = 1;
    if (!rc && P.fs->size(P.fs->ud, col_path, &size) == 0) {
        if (!(rc = afv_col_open(&col, col_path)))
            opened = 1;
    }
    /* the inbox's notes, before the sync sends them */
    if (!rc && opened) {
        afv_sync_progress(m.s, AFV_SYNC_P_CARDS, 0, 0);
        rc = inbox_add(&m.work, &col, &md, r, &pending);
    }
    if (!rc && opened)
        rc = afv_col_meta(&col, &local);
    if (!rc)
        rc = afv_sync_meta(m.s, opened ? &local : NULL, &st);
    if (!rc && m.s->endpoint_changed) { /* a 308: the new endpoint is kept */
        memcpy(acc.endpoint, m.s->endpoint, sizeof(acc.endpoint));
        if (account_write(&acc))
            elog("account: the new endpoint could not be saved");
    }
    if (!rc && st.required == AFV_SYNC_REQ_FULL && mode == AFV_SYNC_NORMAL) {
        r->outcome = AFV_SYNC_FULL_REQUIRED;
        r->upload_ok = st.upload_ok;
        r->download_ok = st.download_ok;
        afv_snprintf(r->message, sizeof(r->message), "%s",
                     st.upload_ok && st.download_ok ? "The server needs a full sync: choose to download its collection or to upload the Vita's."
                     : st.download_ok ? "The server needs a full sync: download its collection to the Vita."
                                      : "The server needs a full sync: upload the Vita's collection.");
    } else if (!rc && mode == AFV_SYNC_FULL_DOWNLOAD) {
        /* rslib meta.rs: a download over a non-empty Vita collection needs a non-empty server */
        if (opened && !local.empty && st.server_empty) {
            afv_sync_say(m.s, "The server's collection is empty and the Vita's is not: only an upload is allowed.");
            rc = AFV_E_SYNC_STATE;
        } else {
            if (opened)
                afv_col_close(&col);
            opened = 0;
            rc = afv_sync_full_download(m.s, col_path);
            if (!rc && !(rc = afv_col_open(&col, col_path)))
                opened = 1;
            /* the inbox again: what the old collection had and the server not, the new one gets */
            if (!rc) {
                AfvSyncResult again;
                memset(&again, 0, sizeof(again));
                rc = inbox_add(&m.work, &col, &md, &again, &pending);
                r->notes_added += again.notes_added;
                r->notes_present = again.notes_present;
            }
            if (!rc && !(rc = afv_col_meta(&col, &local)))
                rc = afv_sync_meta(m.s, &local, &st);
            if (!rc && st.required == AFV_SYNC_REQ_NORMAL)
                rc = afv_sync_normal(m.s, &col, &st);
            if (!rc) {
                synced = 1;
                r->outcome = AFV_SYNC_SYNCED;
            }
        }
    } else if (!rc && mode == AFV_SYNC_FULL_UPLOAD) {
        if (!opened) {
            afv_sync_say(m.s, "The Vita has no collection to upload.");
            rc = AFV_E_SYNC_STATE;
        } else {
            /* rslib meta.rs: never an empty upload over a non-empty server */
            st.upload_ok = !local.empty || st.server_empty;
            rc = afv_sync_full_upload(m.s, &col, &st);
            if (!rc) {
                synced = 1;
                r->outcome = AFV_SYNC_SYNCED;
            }
        }
    } else if (!rc && st.required == AFV_SYNC_REQ_NORMAL) {
        rc = afv_sync_normal(m.s, &col, &st);
        if (!rc) {
            synced = 1;
            r->outcome = AFV_SYNC_SYNCED;
        }
    } else if (!rc) {
        synced = 1; /* no changes: the server has what the collection has */
        r->outcome = AFV_SYNC_NO_CHANGES;
    }
    /* the inbox's notes the server has now are final */
    if (!rc && synced) {
        int done = 0;
        if (!inbox_finalize(&m.work, &done))
            r->notes_done = done;
        pending -= done;
        if (pending < 0)
            pending = 0;
    }
    /* the media (rslib: after the collection, whatever it needed) */
    if (!rc && r->outcome != AFV_SYNC_FULL_REQUIRED && media_open) {
        AfvMediaResult mr;
        if (!(rc = afv_media_sync(m.s, &md, st.server_media_usn, P.media_download, &mr))) {
            r->media_up = mr.uploaded;
            r->media_down = mr.downloaded;
            r->media_recorded = mr.recorded;
        }
    }
    if (opened) {
        sqlite3_stmt *stc;
        if (sqlite3_prepare_v2(col.db, "SELECT count() FROM notes", -1, &stc, NULL) == SQLITE_OK) {
            if (sqlite3_step(stc) == SQLITE_ROW)
                r->notes = sqlite3_column_int64(stc, 0);
            sqlite3_finalize(stc);
        }
        afv_col_close(&col);
    }
    if (media_open)
        afv_media_close(&md);
    r->rc = rc;
    if (rc) {
        afv_snprintf(r->message, sizeof(r->message), "%s", m.s->msg[0] ? m.s->msg : "The sync failed.");
        if (rc == AFV_E_CANCELLED)
            afv_snprintf(r->message, sizeof(r->message), "Stopped.");
    } else if (r->outcome != AFV_SYNC_FULL_REQUIRED) {
        last_sync = now_s();
        afv_snprintf(r->message, sizeof(r->message), "%s",
                     r->outcome == AFV_SYNC_NO_CHANGES && !r->media_up && !r->media_down ? "Already in sync."
                                                                                       : "Synced.");
    }
    write_status(1, acc.endpoint, last_sync, result_name(rc, r->outcome), pending);
    wipe(&acc, sizeof(acc));
    mem_end(&m);
    afv_arena_release(a, mark);
    return rc;
}
