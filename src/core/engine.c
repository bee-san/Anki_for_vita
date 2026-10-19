#include "engine.h"

#include <pthread.h>
#include <stdlib.h>

#include <string.h>

#include "afv_rslib.h"
#include "errors.h"
#include "account.h"
#include "inbox.h"
#include "roots.h"
#include "afv_sha256.h"
#include "index_rslib.h"
#include "jstream.h"
#include "port.h"
#include "store_rslib.h"

#define ARENA_BYTES ((size_t)12 * 1024 * 1024) /* the inbox's batches and one media file (inbox.h) */
#define SQLITE_CACHE_KIB 2048                  /* the bridge's Vita setting (engine/rslib/tests/ram.sh) */
#define SQLITE_SOFT_HEAP_KIB 4096
#define IO_TIMEOUT_SECS 30                     /* rslib's default */

static AfvPlatform P;
static AfvSyncStats last_stats;
static int started;

/* ---------------- small things ---------------- */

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

static int path(char *out, size_t cap, const char *rel)
{
    int n = afv_snprintf(out, cap, "%s/%s", P.root, rel);
    return n < 0 || (size_t)n >= cap ? AFV_E_TOO_LARGE : 0;
}

static void wipe(volatile void *p, size_t n)
{
    volatile uint8_t *b = (volatile uint8_t *)p;
    while (n--)
        *b++ = 0;
}

static int64_t now_s(void)
{
    return P.unix_time ? P.unix_time(P.ud) : 0;
}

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

/* A string or number member of a small JSON object. */
static int json_get(const char *json, size_t n, const char *key, char *out, size_t cap, int64_t *num)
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
            t = afv_jp_next(&p);
            if (out && t == AFV_JP_STR && !p.trunc && p.str_len < cap) {
                memcpy(out, p.str, p.str_len + 1);
                wipe(str, sizeof(str));
                return 0;
            }
            if (num && t == AFV_JP_NUM)
                return afv_jp_int(&p, num) ? AFV_E_PARSE : 0;
            return AFV_E_PARSE;
        }
        if (afv_jp_skip(&p))
            return AFV_E_PARSE;
    }
}

/* ---------------- interface.json, status.json ---------------- */

int afv_engine_start(const AfvPlatform *p)
{
    static const char json[] = "{\"v\":1,\"app\":\"" AFV_APP_NAME "\",\"app_version\":\"" AFV_APP_VERSION
                               "\",\"interfaces\":[1]}\n";
    char dir[AFV_PATH_MAX];
    int rc;
    P = *p;
    started = 1;
    P.fs->mkdir(P.fs->ud, P.root);
    if ((rc = path(dir, sizeof(dir), AFV_PRIVATE)))
        return rc;
    P.fs->mkdir(P.fs->ud, dir);
    if ((rc = path(dir, sizeof(dir), "interface.json")))
        return rc;
    return afv_fs_replace(P.fs, dir, json, sizeof(json) - 1);
}

/* The host name of an endpoint (never a user name, a path or a key). */
static int64_t last_sync_of(AfvArena *a)
{
    char p[AFV_PATH_MAX], *json;
    size_t mark = afv_arena_mark(a), len;
    int64_t v = 0;
    if (!path(p, sizeof(p), "status.json") && !afv_fs_read(P.fs, a, p, 4096, 1, &json, &len))
        json_get(json, len, "last_sync", NULL, 0, &v);
    afv_arena_release(a, mark);
    return v;
}

/* status.json (docs/interface.md), with the inbox's counts as they are now. */
static void write_status(int signed_in, const char *endpoint, int64_t last_sync, const char *result, AfvArena *a)
{
    char buf[512], host[AFV_ENDPOINT_MAX], p[AFV_PATH_MAX];
    int64_t pending = 0, unknown = 0;
    AfvInboxEnv env;
    Fixed f;
    memset(&env, 0, sizeof(env));
    env.fs = P.fs;
    env.root = P.root;
    if (afv_arena_free(a) >= 1024u * 1024u) { /* (the walk reads inbox files whole) */
        int pn = 0, un = 0;
        if (!afv_inbox_pending(&env, a, &pn, &un)) {
            pending = pn;
            unknown = un;
        }
    } else { /* a sign-out, with a small scratch: the inbox has not changed, the last counts hold */
        char *json;
        size_t mark = afv_arena_mark(a), len;
        if (!path(p, sizeof(p), "status.json") && !afv_fs_read(P.fs, a, p, 4096, 1, &json, &len)) {
            json_get(json, len, "pending", NULL, 0, &pending);
            json_get(json, len, "unknown", NULL, 0, &unknown);
        }
        afv_arena_release(a, mark);
    }
    fixed_init(&f, buf, sizeof(buf));
    afv_endpoint_host(endpoint ? endpoint : "", host, sizeof(host));
    afv_sink_puts(&f.sink, signed_in ? "{\"v\":1,\"signed_in\":true,\"server\":" : "{\"v\":1,\"signed_in\":false,\"server\":");
    afv_sink_jstr(&f.sink, host, strlen(host));
    afv_sink_puts(&f.sink, ",\"last_sync\":");
    afv_sink_i64(&f.sink, last_sync);
    afv_sink_puts(&f.sink, ",\"last_result\":\"");
    afv_sink_puts(&f.sink, result);
    afv_sink_puts(&f.sink, "\",\"pending\":");
    afv_sink_i64(&f.sink, pending);
    afv_sink_puts(&f.sink, ",\"unknown\":");
    afv_sink_i64(&f.sink, unknown);
    afv_sink_puts(&f.sink, "}\n");
    if (!f.sink.err && !path(p, sizeof(p), "status.json") && afv_fs_replace(P.fs, p, buf, f.len))
        elog("status.json could not be written");
}

/* ---------------- the account (private/account.json, the .old rule) ---------------- */



/* The account file (src/core/account.c: the one reader and writer). */
static int account_read(AfvArena *a, AfvAccount *acc)
{
    (void)a;
    return afv_account_read(P.fs, P.root, acc);
}

static int account_write(const AfvAccount *acc)
{
    return afv_account_write(P.fs, P.root, acc);
}

/* The extra-roots file's SHA-256 (hex), read in pieces: 0, 1 (none, or over AFV_EXTRA_ROOTS_MAX), < 0. */
static int roots_file_sha(char out[65])
{
    char p[AFV_PATH_MAX], buf[2048];
    uint64_t size;
    void *fh;
    AfvSha256 c;
    uint8_t d[32];
    int k;
    static const char digits[] = "0123456789abcdef";
    if (path(p, sizeof(p), AFV_EXTRA_ROOTS) || P.fs->size(P.fs->ud, p, &size) || !size || size > AFV_EXTRA_ROOTS_MAX)
        return 1;
    if (P.fs->open(P.fs->ud, p, 'r', &fh))
        return 1;
    afv_sha256_init(&c);
    while ((k = P.fs->read(P.fs->ud, fh, buf, sizeof(buf))) > 0)
        afv_sha256_update(&c, buf, (size_t)k);
    P.fs->close(P.fs->ud, fh, 0);
    if (k < 0)
        return AFV_E_SYNC_LOCAL;
    afv_sha256_final(&c, d);
    for (int i = 0; i < 32; i++) {
        out[2 * i] = digits[d[i] >> 4];
        out[2 * i + 1] = digits[d[i] & 15];
    }
    out[64] = '\0';
    return 0;
}

/* The extra roots the bridge may use for endpoint, under the pin (AGENTS.md, Security): *data and
 * *len the file's bytes, read once into the arena and checked against the pin, which the bridge then
 * uses as they are (rsl_config.extra_ca_pem_data: never a file read again later); *data NULL when
 * there is no pin, the host is another or AnkiWeb's (Mozilla's roots only). AFV_E_TLS when the pin is
 * for this host but the file is not the one the user confirmed. */
static int roots_for(AfvArena *a, const char *endpoint, const char *pin_sha, const char *pin_host, const char **data,
                     size_t *len)
{
    char host[AFV_ENDPOINT_MAX], sha[65], p[AFV_PATH_MAX], *buf;
    size_t n;
    *data = NULL;
    *len = 0;
    if (!pin_sha[0])
        return 0;
    afv_endpoint_host(endpoint, host, sizeof(host));
    if (!host[0] || afv_host_is_ankiweb(host) || strcmp(host, pin_host))
        return 0;
    if (path(p, sizeof(p), AFV_EXTRA_ROOTS) || afv_fs_read(P.fs, a, p, AFV_EXTRA_ROOTS_MAX, 0, &buf, &n) || !n)
        return AFV_E_TLS;
    afv_roots_sha256_hex(buf, n, sha);
    if (strcmp(sha, pin_sha))
        return AFV_E_TLS;
    {
        AfvExtraRoots er;
        if (afv_roots_info(buf, n, a, &er) || er.certs != 1 || !er.present)
            return AFV_E_TLS; /* (one certificate, the one the user was shown: audit-afv-deep F5) */
    }
    *data = buf;
    *len = n;
    return 0;
}

int afv_sync_account_load(AfvSyncAccount *out)
{
    uint8_t scratch[8192]; /* (on the caller's stack: a page may call this while a sync runs, F1) */
    AfvArena a;
    AfvAccount acc;
    int rc;
    memset(out, 0, sizeof(*out));
    afv_arena_init(&a, scratch, sizeof(scratch));
    rc = account_read(&a, &acc);
    if (rc < 0)
        return rc;
    if (rc == 0) {
        out->signed_in = 1;
        memcpy(out->endpoint, acc.endpoint, sizeof(out->endpoint));
        memcpy(out->user, acc.user, sizeof(out->user));
    }
    out->last_sync = last_sync_of(&a);
    if (rc == 0 && acc.roots_sha256[0]) {
        char host[AFV_ENDPOINT_MAX], sha[65];
        afv_endpoint_host(acc.endpoint, host, sizeof(host));
        if (!afv_host_is_ankiweb(host) && !strcmp(host, acc.roots_host)) {
            out->extra_roots = 1;
            out->extra_roots_changed = roots_file_sha(sha) || strcmp(sha, acc.roots_sha256);
        }
    }
    afv_account_wipe(&acc);
    return 0;
}

int afv_sync_extra_roots_info(AfvArena *a, AfvExtraRoots *out)
{
    char p[AFV_PATH_MAX], *pem;
    size_t mark = afv_arena_mark(a), len;
    int rc;
    memset(out, 0, sizeof(*out));
    if ((rc = path(p, sizeof(p), AFV_EXTRA_ROOTS)))
        return rc;
    rc = afv_fs_read(P.fs, a, p, AFV_EXTRA_ROOTS_MAX, 0, &pem, &len);
    if (rc == AFV_FS_ABSENT)
        return 0;
    if (!rc)
        rc = afv_roots_info(pem, len, a, out);
    afv_arena_release(a, mark);
    if (!rc && out->certs > 1) { /* (one certificate only, the one the question shows: audit-afv-deep F5) */
        out->present = 0;
        return AFV_E_TLS;
    }
    return rc == AFV_E_TOO_LARGE ? 0 : rc;
}

static int trust(AfvArena *a, const char *trust_sha256)
{
    size_t mark = a ? afv_arena_mark(a) : 0;
    AfvAccount acc;
    char host[AFV_ENDPOINT_MAX], sha[65];
    int rc = account_read(a, &acc);
    if (rc)
        return rc > 0 ? AFV_E_SYNC_AUTH : rc;
    acc.roots_sha256[0] = acc.roots_host[0] = '\0';
    if (trust_sha256) {
        const char *bytes = NULL;
        size_t blen = 0;
        afv_endpoint_host(acc.endpoint, host, sizeof(host));
        /* the file as it is now: its SHA-256 the one confirmed, one certificate (roots_for's checks) */
        if (!host[0] || afv_host_is_ankiweb(host) || roots_file_sha(sha) || strcmp(sha, trust_sha256) ||
            roots_for(a, acc.endpoint, trust_sha256, host, &bytes, &blen) || !bytes) {
            afv_account_wipe(&acc);
            afv_arena_release(a, mark);
            return AFV_E_TLS;
        }
        memcpy(acc.roots_sha256, sha, sizeof(sha));
        afv_snprintf(acc.roots_host, sizeof(acc.roots_host), "%s", host);
    }
    rc = account_write(&acc);
    elog(trust_sha256 ? "account: the extra certificate is trusted for this server" : "account: the extra certificate is no longer trusted");
    afv_account_wipe(&acc);
    if (a)
        afv_arena_release(a, mark);
    return rc;
}

static int sign_out_files(void)
{
    return afv_account_remove(P.fs, P.root);
}

static int sign_out(void)
{
    uint8_t scratch[8192];
    AfvArena a;
    int rc = sign_out_files();
    afv_arena_init(&a, scratch, sizeof(scratch));
    if (!rc) {
        write_status(0, "", last_sync_of(&a), "none", &a); /* (no account: no sync has run since) */
        elog("account: signed out");
    }
    return rc;
}

/* ---------------- the bridge ---------------- */

static int map_rc(int rc)
{
    switch (rc) {
    case RSL_OK: return AFV_OK;
    case RSL_E_AUTH: return AFV_E_SYNC_AUTH;
    case RSL_E_NETWORK: return AFV_E_NET;
    case RSL_E_TLS: return AFV_E_TLS;
    case RSL_E_ARG: return AFV_E_TLS; /* (a bad URL or http://: the endpoint is refused) */
    case RSL_E_SERVER: case RSL_E_CONFLICT: case RSL_E_CLIENT_TOO_OLD: return AFV_E_SYNC_SERVER;
    case RSL_E_CLOCK: return AFV_E_SYNC_CLOCK;
    case RSL_E_SANITY: return AFV_E_SYNC_STATE;
    case RSL_E_TOO_LARGE: return AFV_E_SYNC_TOO_LARGE;
    case RSL_E_CANCELLED: return AFV_E_CANCELLED;
    default: return AFV_E_SYNC_LOCAL;
    }
}

/* A sentence for the screen; the bridge's own text is not logged (it may name a server's file). */
static const char *sentence(int rsl)
{
    switch (rsl) {
    case RSL_E_AUTH: return "The server refused the sign-in: sign in again.";
    case RSL_E_NETWORK: return "Could not reach the server (check the Wi-Fi and the server's address).";
    case RSL_E_TLS: return "The secure connection was refused: the server's certificate is not trusted, is for another host, or has expired (check the date and time).";
    case RSL_E_ARG: return "The server's address must start with https://.";
    case RSL_E_SERVER: return "The server refused the sync.";
    case RSL_E_CONFLICT: return "Another sync of this account is running: try again in a minute.";
    case RSL_E_CLIENT_TOO_OLD: return "The server wants a newer client.";
    case RSL_E_CLOCK: return "The Vita's clock is too far off: set the date and time in Settings.";
    case RSL_E_SANITY: return "The Vita's and the server's collections disagree: the next sync must be a full one.";
    case RSL_E_TOO_LARGE: return "Too large: the collection is over the server's limit, or a reply or a media file is over what the Vita can hold.";
    case RSL_E_CANCELLED: return "Stopped.";
    case RSL_E_DB: return "The Vita's collection could not be read (damaged?).";
    case RSL_E_IO: return "The memory card could not be read or written (full?).";
    default: return "The sync failed.";
    }
}

typedef struct {
    const AfvSyncUi *ui;
    int stage;
} Prog;

static int on_progress(void *user, const rsl_progress *p)
{
    Prog *pr = (Prog *)user;
    if (pr->ui && pr->ui->progress) {
        int stage = pr->stage;
        uint64_t done = 0, total = 0;
        if (p->kind == RSL_PROGRESS_FULL) {
            done = p->transferred;
            total = p->total;
        } else if (p->kind == RSL_PROGRESS_MEDIA) {
            stage = AFV_SYNC_STAGE_MEDIA;
            done = (uint64_t)p->media_downloaded + p->media_uploaded;
        } else if (p->kind == RSL_PROGRESS_NORMAL) {
            stage = AFV_SYNC_STAGE_SYNC;
            done = (uint64_t)p->local_update + p->local_remove + p->remote_update + p->remote_remove;
        }
        pr->ui->progress(pr->ui->ud, stage, done, total);
    }
    return pr->ui && pr->ui->stopped && pr->ui->stopped(pr->ui->ud);
}

/* extra: the pinned extra-roots file, or NULL; host: the host it is pinned for. The bridge trusts the
 * file for that host only (rsl_config.extra_ca_host): a server that moves the account to another
 * host mid-sync gets Mozilla's roots there. */
static rsl_ctx *bridge_new(const char *extra, size_t extra_len, const char *host)
{
    rsl_config cfg;
    char err[160];
    rsl_ctx *ctx;
    memset(&cfg, 0, sizeof(cfg));
    cfg.size = sizeof(cfg);
    char bare[AFV_ENDPOINT_MAX];
    cfg.extra_ca_pem_data = extra; /* (roots_for decided: the pinned bytes for their host, or NULL) */
    cfg.extra_ca_pem_len = extra ? extra_len : 0;
    cfg.extra_ca_host = extra ? host : NULL;
    if (extra && host && host[0] == '[') { /* (an IPv6 address: the bridge takes it without brackets) */
        size_t n = strlen(host);
        afv_snprintf(bare, sizeof(bare), "%.*s", (int)(n > 2 ? n - 2 : 0), host + 1);
        cfg.extra_ca_host = bare;
    }
    cfg.io_timeout_secs = IO_TIMEOUT_SECS;
    cfg.sqlite_cache_kib = SQLITE_CACHE_KIB;
    cfg.sqlite_soft_heap_kib = SQLITE_SOFT_HEAP_KIB;
    if (!(ctx = rsl_new(&cfg, err, sizeof(err))))
        elog("engine: the bridge did not start");
    return ctx;
}

static int net_start(void)
{
    return P.net_start ? P.net_start(P.ud) : 0;
}

static void record_stats(AfvArena *a)
{
    uint64_t cur = 0, peak = 0;
    int64_t sc = 0, sh = 0;
    memset(&last_stats, 0, sizeof(last_stats));
    last_stats.arena_peak = a->peak;
    last_stats.arena_total = afv_sync_arena_bytes();
    if (rsl_heap_stats(&cur, &peak) == RSL_OK)
        last_stats.bridge_heap_peak = peak;
    if (rsl_sqlite_mem(&sc, &sh, 0) == RSL_OK)
        last_stats.sqlite_heap_peak = sh;
}

void afv_sync_stats(AfvSyncStats *st)
{
    *st = last_stats;
}

size_t afv_sync_arena_bytes(void)
{
    return ARENA_BYTES;
}

/* The bridge's SQLite VFS on the Vita names its temporary files etilqs_* in private/ and removes them
 * on close: a crash during a VACUUM or a full upload leaves one as large as the collection (audit-afv-deep
 * F7). Removed before the collection is opened (nothing has them open then). */
static int stale_temp(void *ctx, const char *name, int is_dir)
{
    char p[AFV_PATH_MAX];
    (void)ctx;
    if (!is_dir && !strncmp(name, "etilqs_", 7) && !path(p, sizeof(p), AFV_PRIVATE) &&
        afv_snprintf(p + strlen(p), sizeof(p) - strlen(p), "/%s", name) > 0) {
        P.fs->remove(P.fs->ud, p);
        elog("engine: a temporary file a stopped sync left was removed");
    }
    return 0;
}

static void remove_stale_temps(void)
{
    char dir[AFV_PATH_MAX];
    if (!path(dir, sizeof(dir), AFV_PRIVATE))
        P.fs->list(P.fs->ud, dir, stale_temp, NULL);
}

/* ---------------- sign-in ---------------- */

int afv_sync_sign_in(AfvArena *a, const char *endpoint, const char *user, const char *password, const AfvSyncUi *ui,
                     char *msg, size_t cap)
{
    return afv_sync_sign_in_trusting(a, endpoint, user, password, NULL, ui, msg, cap);
}

static int sign_in(AfvArena *a, const char *endpoint, const char *user, const char *password, const char *trust_sha256,
                   const AfvSyncUi *ui, char *msg, size_t cap)
{
    char host[AFV_ENDPOINT_MAX], ep[AFV_ENDPOINT_MAX];
    const char *use = NULL;
    size_t use_len = 0, mark = afv_arena_mark(a);
    AfvAccount acc;
    Prog pr = {ui, AFV_SYNC_STAGE_SIGN_IN};
    rsl_ctx *ctx;
    int rc, rr;
    msg[0] = '\0';
    if (!started)
        return AFV_E_SYNC_LOCAL;
    if (!user || !*user || strlen(user) >= AFV_USER_MAX || !password || !*password ||
        strlen(password) >= AFV_PASSWORD_MAX) {
        afv_snprintf(msg, cap, "Enter the user name and the password.");
        return AFV_E_SYNC_AUTH;
    }
    if (!endpoint || !*endpoint)
        endpoint = AFV_ANKIWEB;
    /* one grammar before any use (audit-afv-app F1): what the pages show is the host that is used */
    if (afv_endpoint_lower(endpoint, ep, sizeof(ep))) {
        afv_snprintf(msg, cap, "Type the server's address as https://name/ (or https://name:port/path/).");
        return AFV_E_SYNC_SERVER;
    }
    endpoint = ep;
    afv_endpoint_host(endpoint, host, sizeof(host));
    if (trust_sha256) { /* (checked before any network call) */
        if (!host[0] || afv_host_is_ankiweb(host)) {
            afv_snprintf(msg, cap, "AnkiWeb never uses an extra certificate.");
            return AFV_E_TLS;
        }
        if (strlen(trust_sha256) != 64 || roots_for(a, endpoint, trust_sha256, host, &use, &use_len) || !use) {
            afv_snprintf(msg, cap, "The certificate file is not the one shown: check it again.");
            afv_arena_release(a, mark);
            return AFV_E_TLS;
        }
    }
    if ((rc = net_start())) {
        afv_snprintf(msg, cap, "The network did not start (check the Wi-Fi).");
        afv_arena_release(a, mark);
        return AFV_E_NET;
    }
    if (!(ctx = bridge_new(use, use_len, host))) {
        afv_snprintf(msg, cap, "The sync engine did not start (the certificate file?).");
        afv_arena_release(a, mark);
        return AFV_E_TLS;
    }
    memset(&acc, 0, sizeof(acc));
    if (use) {
        afv_snprintf(acc.roots_sha256, sizeof(acc.roots_sha256), "%s", trust_sha256);
        afv_snprintf(acc.roots_host, sizeof(acc.roots_host), "%s", host);
    }
    if (ui && ui->progress)
        ui->progress(ui->ud, AFV_SYNC_STAGE_SIGN_IN, 0, 0);
    rr = rsl_login(ctx, endpoint, user, password, acc.hkey, sizeof(acc.hkey), on_progress, &pr);
    rc = map_rc(rr);
    if (!rc) {
        afv_snprintf(acc.endpoint, sizeof(acc.endpoint), "%s", endpoint);
        afv_snprintf(acc.user, sizeof(acc.user), "%s", user);
        if ((rc = account_write(&acc)))
            afv_snprintf(msg, cap, "Signed in, but the key could not be saved (memory card?).");
        else
            afv_snprintf(msg, cap, "Signed in.");
    } else {
        afv_snprintf(msg, cap, "%s", rr == RSL_E_AUTH ? "Wrong user name or password." : sentence(rr));
    }
    afv_account_wipe(&acc);
    rsl_free(ctx);
    elog("account: sign-in %s (%d)", rc ? "failed" : "done", rc);
    if (!rc)
        write_status(1, endpoint, last_sync_of(a), "none", a); /* (no sync has run since the sign-in) */
    afv_arena_release(a, mark);
    return rc;
}

/* ---------------- one sync ---------------- */

/* The inbox step's progress, a note at a time (audit-afv-deep F8). */
typedef struct {
    const AfvSyncUi *ui;
    int total;
} InboxProg;

static void inbox_progress(void *ud, int done)
{
    InboxProg *ip = (InboxProg *)ud;
    if (ip->ui && ip->ui->progress)
        ip->ui->progress(ip->ui->ud, AFV_SYNC_STAGE_INBOX, (uint64_t)done,
                         (uint64_t)(done > ip->total ? done : ip->total));
}

/* The sentence for an inbox step that stopped on a problem that is not a note's (audit-afv-deep F4). */
static void inbox_sentence(int rc, char *msg, size_t cap)
{
    afv_snprintf(msg, cap, "%s",
                 rc == AFV_E_OOM        ? "Not enough memory to take the inbox's notes: they wait for the next sync."
                 : rc == AFV_E_CANCELLED ? "Cancelled: the inbox's notes not taken yet wait for the next sync."
                                         : "The memory card could not be read or written (full?): the inbox's notes wait for the next sync.");
}

static const char *result_name(int rc, int outcome)
{
    if (rc == AFV_E_CANCELLED)
        return "cancelled";
    if (rc)
        return "error";
    return outcome == AFV_SYNC_FULL_REQUIRED ? "full_sync_needed" : "ok";
}

static int stop_check(void *ud)
{
    const AfvSyncUi *ui = (const AfvSyncUi *)ud;
    return ui && ui->stopped && ui->stopped(ui->ud);
}

static void log_cb(void *ud, const char *line)
{
    (void)ud;
    if (P.log)
        P.log(P.ud, line);
}

static int sync_run(AfvArena *a, int mode, const AfvSyncUi *ui, AfvSyncResult *r)
{
    size_t mark = afv_arena_mark(a);
    char col[AFV_PATH_MAX], media[AFV_PATH_MAX], mdb[AFV_PATH_MAX];
    AfvAccount acc;
    AfvStore store;
    AfvStoreRslib srs;
    AfvInboxEnv env;
    AfvInboxCounts k, fin;
    rsl_ctx *ctx = NULL;
    rsl_auth auth;
    rsl_sync_out out;
    Prog pr = {ui, AFV_SYNC_STAGE_SYNC};
    int rc, rr = RSL_OK, synced = 0, opened = 0, pending = 0, uploaded = 0;
    InboxProg iprog;
    int64_t mod_before = 0, usn_before = 0;
    int64_t last_sync, col_mod = 0, col_usn = 0;
    memset(r, 0, sizeof(*r));
    r->index_keys = -1;
    memset(&k, 0, sizeof(k));
    memset(&fin, 0, sizeof(fin));
    memset(&env, 0, sizeof(env));
    memset(&acc, 0, sizeof(acc));
    if (!started)
        return r->rc = AFV_E_SYNC_LOCAL;
    env.fs = P.fs;
    env.root = P.root;
    env.now = now_s();
    env.log = log_cb;
    env.stopped = stop_check;
    env.stop_ud = (void *)ui;
    iprog.ui = ui;
    iprog.total = 0;
    env.progress = inbox_progress;
    env.progress_ud = &iprog;
    if (afv_arena_free(a) < ARENA_BYTES) {
        afv_snprintf(r->message, sizeof(r->message), "Not enough memory to sync.");
        return r->rc = AFV_E_OOM;
    }
    if ((rc = account_read(a, &acc))) {
        afv_snprintf(r->message, sizeof(r->message), "%s",
                     rc > 0 ? "Sign in first." : "The account file is damaged: sign out and in again.");
        return r->rc = AFV_E_SYNC_AUTH;
    }
    last_sync = last_sync_of(a);
    if ((rc = path(col, sizeof(col), AFV_COLLECTION)) || (rc = path(media, sizeof(media), AFV_MEDIA_DIR)) ||
        (rc = path(mdb, sizeof(mdb), AFV_MEDIA_DB)))
        goto done;
    P.fs->mkdir(P.fs->ud, media);
    if ((rc = net_start())) {
        rc = AFV_E_NET;
        afv_snprintf(r->message, sizeof(r->message), "The network did not start (check the Wi-Fi).");
        goto done;
    }
    {
        const char *use = NULL;
        size_t use_len = 0;
        if (roots_for(a, acc.endpoint, acc.roots_sha256, acc.roots_host, &use, &use_len)) {
            rc = AFV_E_TLS;
            afv_snprintf(r->message, sizeof(r->message),
                         "The server's certificate file has changed: confirm it again on the Account screen.");
            goto done;
        }
        if (!(ctx = bridge_new(use, use_len, acc.roots_host))) {
            rc = AFV_E_TLS;
            afv_snprintf(r->message, sizeof(r->message), "The sync engine did not start (the certificate file?).");
            goto done;
        }
    }
    remove_stale_temps();
    if ((rr = rsl_open(ctx, col, media, mdb)) != RSL_OK) {
        rc = map_rc(rr);
        goto bridge_error;
    }
    opened = 1;
    afv_store_rslib(&srs, &store, ctx, P.fs, media);
    env.store = &store;
    auth.endpoint = acc.endpoint;
    auth.hkey = acc.hkey;
    /* 1. the sync that brings the collection up to date (AnkiDroid's Sync.kt: normal sync first; a full one only on the user's answer) */
    if (ui && ui->progress)
        ui->progress(ui->ud, AFV_SYNC_STAGE_CHECK, 0, 0);
    memset(&out, 0, sizeof(out));
    rsl_collection_info(ctx, &mod_before, &usn_before);
    rr = rsl_sync(ctx, &auth, mode == AFV_SYNC_NORMAL ? RSL_SYNC_MEDIA : 0, &out, on_progress, &pr);
    if (rr == RSL_OK && out.new_endpoint[0]) { /* the server moved the account (account.c: the grammar, the pin) */
        int had_pin = acc.roots_sha256[0] != '\0';
        int moved = afv_account_follow(&acc, out.new_endpoint);
        if (moved < 0) {
            elog("account: the server's new address is not one the app takes: the old one stays");
        } else if (moved) {
            auth.endpoint = acc.endpoint;
            if (had_pin && !acc.roots_sha256[0])
                elog("account: the account moved to another host: its extra certificate is no longer trusted");
            if (account_write(&acc))
                elog("account: the new endpoint could not be saved");
            else
                elog("account: the server moved the account to a new endpoint");
        }
    }
    if (rr != RSL_OK) {
        rc = map_rc(rr);
        goto bridge_error;
    }
    if (out.required == RSL_SYNC_FULL_REQUIRED) {
        r->upload_ok = out.upload_ok;
        r->download_ok = out.download_ok;
        if (mode == AFV_SYNC_NORMAL) {
            r->outcome = AFV_SYNC_FULL_REQUIRED;
            afv_snprintf(r->message, sizeof(r->message), "%s",
                         out.upload_ok && out.download_ok ? "The server needs a full sync: download its collection, or upload the Vita's."
                         : out.download_ok ? "The server needs a full sync: download its collection to the Vita."
                                           : "The server needs a full sync: upload the Vita's collection.");
        } else if (mode == AFV_SYNC_FULL_UPLOAD && !out.upload_ok) {
            rc = AFV_E_SYNC_STATE; /* rslib meta.rs: never an empty upload over a non-empty server */
            afv_snprintf(r->message, sizeof(r->message), "The Vita's collection is empty and the server's is not: only a download is allowed.");
        } else if (mode == AFV_SYNC_FULL_DOWNLOAD && !out.download_ok) {
            rc = AFV_E_SYNC_STATE;
            afv_snprintf(r->message, sizeof(r->message), "The server's collection is empty and the Vita's is not: only an upload is allowed.");
        } else {
            int upload = mode == AFV_SYNC_FULL_UPLOAD;
            if (upload) {
                /* docs/interface.md: a chosen full upload takes the inbox into the Vita's collection
                 * first, and the upload sends it. upload_ok above is the server's answer for the
                 * collection as it was before the inbox, so the inbox never makes an upload possible
                 * that was not (an empty Vita over the server's collection stays refused). */
                afv_inbox_pending(&env, a, &iprog.total, NULL);
                if (ui && ui->progress)
                    ui->progress(ui->ud, AFV_SYNC_STAGE_INBOX, 0, (uint64_t)iprog.total);
                if ((rc = afv_inbox_add(&env, a, &k))) {
                    inbox_sentence(rc, r->message, sizeof(r->message));
                    goto done;
                }
                uploaded = 1;
            }
            pr.stage = upload ? AFV_SYNC_STAGE_UPLOAD : AFV_SYNC_STAGE_DOWNLOAD;
            if ((rr = rsl_full_sync(ctx, &auth, upload, RSL_SYNC_MEDIA, on_progress, &pr)) != RSL_OK) {
                rc = map_rc(rr);
                goto bridge_error;
            }
            synced = 1;
            r->outcome = AFV_SYNC_SYNCED;
        }
    } else {
        int64_t mod_after = 0, usn_after = 0;
        synced = 1;
        /* rslib says "no changes" after a normal sync that moved some (audit-afv-deep F2): the
         * collection's mod and usn tell */
        rsl_collection_info(ctx, &mod_after, &usn_after);
        r->outcome = out.required == RSL_SYNC_NO_CHANGES && mod_after == mod_before && usn_after == usn_before
                         ? AFV_SYNC_NO_CHANGES
                         : AFV_SYNC_SYNCED;
        if (mode != AFV_SYNC_NORMAL && (rr = rsl_media_sync(ctx, &auth, on_progress, &pr)) != RSL_OK) {
            rc = map_rc(rr);
            goto bridge_error;
        }
    }
    if (out.server_message[0]) /* the server's own note to the user, as given */
        afv_snprintf(r->message, sizeof(r->message), "%s", out.server_message);
    /* 2. the inbox, into the collection the server has just given (or, for a chosen upload, above): GUIDs and duplicate_check are
     * checked against that fresh copy (docs/interface.md). Never before a sync succeeded: a new or
     * stale collection is never changed, so it is never offered as an upload over the server's
     * (rslib meta.rs: upload_ok = !local.empty || remote.empty). After a full download its notes
     * that the server did not have come back from the inbox, whose files stay until final. A second
     * normal sync sends what it changed (col.mod moved). */
    if (synced && !uploaded) { /* (a chosen upload took the inbox before it, and sent it) */
        int64_t mod1 = 0;
        afv_inbox_pending(&env, a, &iprog.total, NULL);
        if (ui && ui->progress)
            ui->progress(ui->ud, AFV_SYNC_STAGE_INBOX, 0, (uint64_t)iprog.total);
        if ((rr = rsl_collection_info(ctx, &col_mod, &col_usn)) != RSL_OK) {
            rc = map_rc(rr);
            goto bridge_error;
        }
        if ((rc = afv_inbox_add(&env, a, &k))) {
            inbox_sentence(rc, r->message, sizeof(r->message));
            goto done;
        }
        if ((rr = rsl_collection_info(ctx, &mod1, &col_usn)) != RSL_OK) {
            rc = map_rc(rr);
            goto bridge_error;
        }
        if (mod1 != col_mod || k.inserted > 0) {
            pr.stage = AFV_SYNC_STAGE_SYNC;
            memset(&out, 0, sizeof(out));
            if ((rr = rsl_sync(ctx, &auth, RSL_SYNC_MEDIA, &out, on_progress, &pr)) != RSL_OK) {
                rc = map_rc(rr);
                goto bridge_error;
            }
            if (out.required == RSL_SYNC_FULL_REQUIRED) { /* (the server changed again meanwhile) */
                r->outcome = AFV_SYNC_FULL_REQUIRED;
                r->upload_ok = out.upload_ok;
                r->download_ok = out.download_ok;
                synced = 0;
            } else {
                r->outcome = AFV_SYNC_SYNCED;
            }
        }
    }
    /* 3. the inbox's notes the server has now are final (decided by the sync's own success, never
     * by usn: rslib clears the pending usns before a full upload is accepted) */
    if (synced && !(rc = afv_inbox_finalize(&env, a, &fin)))
        r->notes_done = fin.final_now;
    /* 4. the duplicate indexes, of the collection now in step with the server (a failure is logged
     * and leaves the clients the index they had: never a reason to call the sync failed) */
    if (synced && !rc) {
        AfvIndexRun ir;
        int64_t mod_ms = 0, usn = 0;
        if (ui && ui->progress)
            ui->progress(ui->ud, AFV_SYNC_STAGE_INDEX, 0, 0);
        rsl_counts c;
        memset(&c, 0, sizeof(c));
        if (rsl_collection_info(ctx, &mod_ms, &usn) == RSL_OK && rsl_get_counts(ctx, &c) == RSL_OK &&
            !afv_index_rslib(ctx, P.fs, P.root, a, mod_ms, now_s() * 1000, c.notes, log_cb, NULL, &ir) && ir.requests)
            r->index_keys = ir.keys;
    }
    goto done;
bridge_error:
    if (rr == RSL_E_AUTH) { /* AnkiDroid: a refused host key signs out */
        sign_out_files();
        elog("account: the server refused the host key: signed out");
    }
    afv_snprintf(r->message, sizeof(r->message), "%s", sentence(rr));
    elog("engine: the sync stopped (bridge %d)", rr);
done:
    if (opened) {
        rsl_counts c;
        if (rsl_get_counts(ctx, &c) == RSL_OK)
            r->notes = c.notes;
        rsl_close(ctx);
    }
    if (ctx)
        rsl_free(ctx);
    r->notes_added = k.added;
    r->notes_present = k.exists;
    r->notes_duplicate = k.duplicate;
    r->notes_rejected = k.rejected;
    if (afv_inbox_pending(&env, a, &pending, NULL))
        pending = 0;
    r->notes_pending = pending;
    r->rc = rc;
    if (!rc && r->outcome != AFV_SYNC_FULL_REQUIRED) {
        last_sync = now_s();
        if (!r->message[0])
            afv_snprintf(r->message, sizeof(r->message), "%s", r->outcome == AFV_SYNC_NO_CHANGES ? "Already in sync." : "Synced.");
    } else if (rc && !r->message[0]) {
        afv_snprintf(r->message, sizeof(r->message), "The sync failed.");
    }
    write_status(rr != RSL_E_AUTH, acc.endpoint, last_sync, result_name(rc, r->outcome), a);
    afv_account_wipe(&acc);
    record_stats(a);
    afv_arena_release(a, mark);
    return rc;
}

/* ---------------- one writing call at a time (audit F1) ---------------- */

/* A sync, a sign-in, a trust change or a sign-out runs alone: another, from any thread, is refused at
 * once with AFV_E_BUSY (never a wait: a page that asks during a sync must not block the screen). The
 * reads (afv_sync_account_load, afv_sync_extra_roots_info) need no turn: the file layers lock their
 * tables, and they only read the account and the roots file, which the writers replace by the .old
 * rule. */
static pthread_mutex_t busy_mu = PTHREAD_MUTEX_INITIALIZER;

int afv_sync_run(AfvArena *a, int mode, const AfvSyncUi *ui, AfvSyncResult *r)
{
    int rc;
    if (pthread_mutex_trylock(&busy_mu)) {
        memset(r, 0, sizeof(*r));
        r->index_keys = -1;
        r->rc = AFV_E_BUSY;
        afv_snprintf(r->message, sizeof(r->message), "A sync is running already.");
        return AFV_E_BUSY;
    }
    rc = sync_run(a, mode, ui, r);
    pthread_mutex_unlock(&busy_mu);
    return rc;
}

int afv_sync_sign_in_trusting(AfvArena *a, const char *endpoint, const char *user, const char *password,
                              const char *trust_sha256, const AfvSyncUi *ui, char *msg, size_t cap)
{
    int rc;
    if (pthread_mutex_trylock(&busy_mu)) {
        afv_snprintf(msg, cap, "The sync engine is busy: try again when the sync has ended.");
        return AFV_E_BUSY;
    }
    rc = sign_in(a, endpoint, user, password, trust_sha256, ui, msg, cap);
    pthread_mutex_unlock(&busy_mu);
    return rc;
}

int afv_sync_trust(AfvArena *a, const char *trust_sha256)
{
    int rc;
    if (pthread_mutex_trylock(&busy_mu))
        return AFV_E_BUSY;
    rc = trust(a, trust_sha256);
    pthread_mutex_unlock(&busy_mu);
    return rc;
}

int afv_sync_sign_out(void)
{
    int rc;
    if (pthread_mutex_trylock(&busy_mu))
        return AFV_E_BUSY;
    rc = sign_out();
    pthread_mutex_unlock(&busy_mu);
    return rc;
}

/* ---------------- the Self-test page (a debug build) ---------------- */

static void scratch_remove(const char *dir)
{
    static const char *const files[] = {"collection.anki2", "collection.anki2-wal", "collection.anki2-shm",
                                        "collection.anki2-journal", "collection.media.db", "collection.media.db-wal",
                                        "collection.media.db-shm", "collection.media.db-journal"};
    char p[AFV_PATH_MAX];
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++)
        if (afv_snprintf(p, sizeof(p), "%s/%s", dir, files[i]) > 0)
            P.fs->remove(P.fs->ud, p);
    if (afv_snprintf(p, sizeof(p), "%s/collection.media", dir) > 0 && P.fs->rmdir)
        P.fs->rmdir(P.fs->ud, p);
    if (P.fs->rmdir)
        P.fs->rmdir(P.fs->ud, dir);
}

static int self_collection(char *line, size_t cap)
{
    char dir[AFV_PATH_MAX], col[AFV_PATH_MAX], media[AFV_PATH_MAX], mdb[AFV_PATH_MAX];
    rsl_counts c;
    rsl_ctx *ctx;
    int rr;
    if (path(dir, sizeof(dir), AFV_PRIVATE "/selftest") || afv_snprintf(col, sizeof(col), "%s/collection.anki2", dir) <= 0 ||
        afv_snprintf(media, sizeof(media), "%s/collection.media", dir) <= 0 ||
        afv_snprintf(mdb, sizeof(mdb), "%s/collection.media.db", dir) <= 0)
        return AFV_E_SYNC_LOCAL;
    scratch_remove(dir); /* (a leftover of an earlier run) */
    P.fs->mkdir(P.fs->ud, dir);
    P.fs->mkdir(P.fs->ud, media);
    if (!(ctx = bridge_new(NULL, 0, NULL))) {
        afv_snprintf(line, cap, "Collection: the sync engine did not start.");
        return AFV_E_SYNC_LOCAL;
    }
    memset(&c, 0, sizeof(c));
    rr = rsl_open(ctx, col, media, mdb);
    if (rr == RSL_OK) {
        rr = rsl_get_counts(ctx, &c);
        rsl_close(ctx);
    }
    rsl_free(ctx);
    scratch_remove(dir);
    if (rr != RSL_OK) {
        afv_snprintf(line, cap, "Collection: a scratch collection could not be made (%d).", rr);
        return map_rc(rr);
    }
    afv_snprintf(line, cap, "Collection: a scratch collection was made, opened, closed and removed (%lld note types).",
                 (long long)c.notetypes);
    return 0;
}

static int self_inbox(AfvArena *a, char *line, size_t cap)
{
    AfvInboxEnv env;
    AfvInboxDry d;
    size_t mark = afv_arena_mark(a);
    int rc;
    memset(&env, 0, sizeof(env));
    env.fs = P.fs;
    env.root = P.root;
    env.now = now_s();
    rc = afv_inbox_dry_run(&env, a, &d);
    afv_arena_release(a, mark);
    if (rc) {
        afv_snprintf(line, cap, "Inbox: the inbox could not be read (%d).", rc);
        return rc;
    }
    afv_snprintf(line, cap,
                 "Inbox: %d notes of %d clients checked, nothing changed: %d would be taken, %d rejected, %d of a "
                 "later version and %d names left alone.",
                 d.notes, d.clients, d.ok, d.rejected, d.unknown, d.left);
    return 0;
}

static int self_index(AfvArena *a, char *line, size_t cap)
{
    char col[AFV_PATH_MAX], media[AFV_PATH_MAX], mdb[AFV_PATH_MAX];
    uint64_t size;
    AfvIndexRun ir;
    rsl_counts c;
    rsl_ctx *ctx;
    int rr, rc;
    memset(&ir, 0, sizeof(ir));
    if (path(col, sizeof(col), AFV_COLLECTION) || path(media, sizeof(media), AFV_MEDIA_DIR) ||
        path(mdb, sizeof(mdb), AFV_MEDIA_DB))
        return AFV_E_SYNC_LOCAL;
    if (P.fs->size(P.fs->ud, col, &size)) { /* (never made here: the first sync makes it) */
        afv_snprintf(line, cap, "Index: no collection yet (it comes with the first sync).");
        return 0;
    }
    if (!(ctx = bridge_new(NULL, 0, NULL))) {
        afv_snprintf(line, cap, "Index: the sync engine did not start.");
        return AFV_E_SYNC_LOCAL;
    }
    memset(&c, 0, sizeof(c));
    if ((rr = rsl_open(ctx, col, media, mdb)) != RSL_OK) {
        rsl_free(ctx);
        afv_snprintf(line, cap, "Index: the collection could not be opened (%d).", rr);
        return map_rc(rr);
    }
    rsl_get_counts(ctx, &c);
    rc = afv_index_rslib_dry(ctx, P.fs, P.root, a, c.notes, &ir);
    rsl_close(ctx);
    rsl_free(ctx);
    if (rc) {
        afv_snprintf(line, cap, "Index: an index could not be built (%d).", rc);
        return rc;
    }
    afv_snprintf(line, cap, "Index: %d requests, %lld keys from %lld notes (built in memory, nothing written).",
                 ir.requests, (long long)ir.keys, (long long)c.notes);
    return 0;
}

/* TLS: the bridge's probe (a handshake and the certificate's checks, no request) of host[:port]. */
static int self_tls(AfvArena *a, const char *tls_host, char *line, size_t cap)
{
    char host[AFV_ENDPOINT_MAX];
    const char *colon;
    long port = 443;
    rsl_tls_probe_out out;
    rsl_ctx *ctx;
    int rr;
    if (!tls_host || !tls_host[0])
        tls_host = "sync.ankiweb.net";
    colon = strrchr(tls_host, ':');
    if (colon && !strchr(colon, ']')) {
        port = strtol(colon + 1, NULL, 10);
        afv_snprintf(host, sizeof(host), "%.*s", (int)(colon - tls_host), tls_host);
    } else {
        afv_snprintf(host, sizeof(host), "%s", tls_host);
    }
    {
        AfvAccount acc;
        char ep[AFV_ENDPOINT_MAX];
        const char *pem = NULL;
        size_t pem_len = 0;
        ctx = NULL;
        if (port >= 1 && port <= 65535 && afv_account_read(P.fs, P.root, &acc) == 0 && acc.roots_sha256[0] &&
            afv_snprintf(ep, sizeof(ep), "https://%s:%ld/", host, port) > 0)
            roots_for(a, ep, acc.roots_sha256, acc.roots_host, &pem, &pem_len); /* (the pin, for its host only) */
        afv_account_wipe(&acc);
        if (port >= 1 && port <= 65535)
            ctx = bridge_new(pem, pem_len, host);
    }
    if (!ctx) {
        afv_snprintf(line, cap, "TLS: the probe could not start.");
        return AFV_E_TLS;
    }
    memset(&out, 0, sizeof(out));
    rr = rsl_tls_probe(ctx, host, (uint16_t)port, &out);
    rsl_free(ctx);
    if (rr != RSL_OK) {
        afv_snprintf(line, cap, "TLS: %s: %s", host, sentence(rr));
        return map_rc(rr);
    }
    afv_snprintf(line, cap, "TLS: %s: TLS 1.%d, the certificate checks out (valid until %lld, the Vita's clock %lld).",
                 host, out.tls_version == 0x0304 ? 3 : 2, (long long)out.not_after, (long long)out.now);
    return 0;
}

/* ROOTS: the bundled roots' count and their pin (SHA-256), as the bridge compiled them in. */
static int self_roots(char *line, size_t cap)
{
    uint32_t count = 0;
    uint8_t sha[32];
    char hex[17];
    static const char digits[] = "0123456789abcdef";
    if (rsl_builtin_roots(&count, sha) != RSL_OK) {
        afv_snprintf(line, cap, "Roots: the bundled roots could not be read.");
        return AFV_E_TLS;
    }
    for (int i = 0; i < 8; i++) {
        hex[2 * i] = digits[sha[i] >> 4];
        hex[2 * i + 1] = digits[sha[i] & 15];
    }
    hex[16] = '\0';
    afv_snprintf(line, cap, "Roots: %u bundled roots, pin %s.", (unsigned)count, hex);
    return 0;
}

int afv_sync_self_test(AfvArena *a, int step, const char *tls_host, const AfvSyncUi *ui, char *line, size_t cap)
{
    int rc;
    (void)tls_host, (void)ui;
    line[0] = '\0';
    if (!started)
        return AFV_E_SYNC_LOCAL;
    if (pthread_mutex_trylock(&busy_mu)) {
        afv_snprintf(line, cap, "The sync engine is busy: the self-test waits for the sync to end.");
        return AFV_E_BUSY;
    }
    switch (step) {
    case AFV_SELF_COLLECTION: rc = self_collection(line, cap); break;
    case AFV_SELF_INBOX: rc = self_inbox(a, line, cap); break;
    case AFV_SELF_INDEX: rc = self_index(a, line, cap); break;
    case AFV_SELF_TLS: rc = self_tls(a, tls_host, line, cap); break;
    case AFV_SELF_ROOTS: rc = self_roots(line, cap); break;
    default: rc = AFV_E_SYNC_LOCAL; break;
    }
    elog("self check: step %d %s", step, rc ? "failed" : "passed"); /* (no step names a user, a key or card text) */
    pthread_mutex_unlock(&busy_mu);
    return rc;
}
