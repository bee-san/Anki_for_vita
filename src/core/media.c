#include "media.h"

#include <string.h>

#include "sync_int.h"
#include "bearssl.h"
#include "errors.h"
#include "port.h"
#include "sqlite3.h"
#include "crc32.h"

#define BUF 32768
#define META_MAX 16384 /* a download zip's _meta: 25 names */

/* ---------------- the media state ---------------- */

static int m_error(AfvMedia *m, int rc)
{
    afv_snprintf(m->err, sizeof(m->err), "media.db: %s (%d)", m->db ? sqlite3_errmsg(m->db) : "closed", rc);
    return rc == SQLITE_NOMEM ? AFV_E_SYNC_TOO_LARGE : AFV_E_SYNC_LOCAL;
}

static int m_exec(AfvMedia *m, const char *sql)
{
    int rc = sqlite3_exec(m->db, sql, NULL, NULL, NULL);
    return rc == SQLITE_OK ? 0 : m_error(m, rc);
}

static int m_prep(AfvMedia *m, const char *sql, sqlite3_stmt **st)
{
    int rc = sqlite3_prepare_v2(m->db, sql, -1, st, NULL);
    return rc == SQLITE_OK ? 0 : m_error(m, rc);
}

static int m_done(AfvMedia *m, sqlite3_stmt *st)
{
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? 0 : m_error(m, rc);
}

int afv_media_open(AfvMedia *m, const char *db_path, const char *folder)
{
    int rc;
    memset(m, 0, sizeof(*m));
    if (strlen(folder) >= sizeof(m->folder))
        return AFV_E_SYNC_LOCAL;
    memcpy(m->folder, folder, strlen(folder) + 1);
    rc = sqlite3_open_v2(db_path, &m->db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, NULL);
    if (rc != SQLITE_OK) {
        rc = m_error(m, rc);
        sqlite3_close(m->db);
        m->db = NULL;
        return rc;
    }
    rc = m_exec(m, "PRAGMA journal_mode=PERSIST; PRAGMA synchronous=FULL; PRAGMA cache_size=-256;"
                   "CREATE TABLE IF NOT EXISTS media (fname TEXT NOT NULL PRIMARY KEY, sha1 TEXT,"
                   " local INTEGER NOT NULL, dirty INTEGER NOT NULL);"
                   "CREATE INDEX IF NOT EXISTS media_dirty ON media (dirty) WHERE dirty = 1;"
                   "CREATE TABLE IF NOT EXISTS meta (last_usn INTEGER NOT NULL);"
                   "INSERT INTO meta (last_usn) SELECT 0 WHERE NOT EXISTS (SELECT 1 FROM meta)");
    if (rc)
        afv_media_close(m);
    return rc;
}

void afv_media_close(AfvMedia *m)
{
    if (m->db)
        sqlite3_close(m->db);
    m->db = NULL;
}

static void hex_of(const uint8_t *d, int n, char *out)
{
    static const char digits[] = "0123456789abcdef";
    for (int i = 0; i < n; i++) {
        out[2 * i] = digits[d[i] >> 4];
        out[2 * i + 1] = digits[d[i] & 15];
    }
    out[2 * n] = '\0';
}

int afv_media_add_local(AfvMedia *m, const char *name, const uint8_t sha1[20])
{
    sqlite3_stmt *st;
    char hex[41];
    int rc = m_prep(m, "INSERT OR REPLACE INTO media (fname, sha1, local, dirty) VALUES (?1, ?2, 1, 1)", &st);
    if (rc)
        return rc;
    hex_of(sha1, 20, hex);
    sqlite3_bind_text(st, 1, name, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, hex, 40, SQLITE_TRANSIENT);
    return m_done(m, st);
}

int afv_media_count(AfvMedia *m, int64_t *n)
{
    sqlite3_stmt *st;
    int rc = m_prep(m, "SELECT count() FROM media WHERE sha1 IS NOT NULL", &st);
    if (rc)
        return rc;
    rc = sqlite3_step(st);
    *n = rc == SQLITE_ROW ? sqlite3_column_int64(st, 0) : 0;
    sqlite3_finalize(st);
    return rc == SQLITE_ROW ? 0 : m_error(m, rc);
}

static int get_usn(AfvMedia *m, int64_t *usn)
{
    sqlite3_stmt *st;
    int rc = m_prep(m, "SELECT last_usn FROM meta", &st);
    if (rc)
        return rc;
    rc = sqlite3_step(st);
    *usn = rc == SQLITE_ROW ? sqlite3_column_int64(st, 0) : 0;
    sqlite3_finalize(st);
    return rc == SQLITE_ROW ? 0 : m_error(m, rc);
}

static int set_usn(AfvMedia *m, int64_t usn)
{
    sqlite3_stmt *st;
    int rc = m_prep(m, "UPDATE meta SET last_usn = ?1", &st);
    if (rc)
        return rc;
    sqlite3_bind_int64(st, 1, usn);
    return m_done(m, st);
}

/* A name the media folder can hold (rslib's checks on the server: no separators, at most 255
 * bytes; and no control characters or characters a FAT name cannot have). */
static int valid_name(const char *n, size_t len)
{
    if (!len || len > AFV_MEDIA_NAME_MAX || !strcmp(n, ".") || !strcmp(n, ".."))
        return 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)n[i];
        if (c < 0x20 || c == 0x7F || strchr("/\\:*?\"<>|", c))
            return 0;
    }
    return 1;
}

/* ---------------- JSON results (rslib JsonResult: {"data", "err"}) ---------------- */

typedef int (*DataFn)(AfvSync *s, AfvJp *p, void *ud);

typedef struct {
    DataFn data;
    void *ud;
    int got, err;
} Result;

static int result_resp(AfvSync *s, AfvJp *p, void *ud)
{
    Result *r = (Result *)ud;
    int rc;
    if (afv_jp_next(p) != AFV_JP_OBJ)
        return AFV_E_HTTP;
    for (;;) {
        AfvJpTok t = afv_jp_next(p);
        if (t == AFV_JP_OBJ_END)
            break;
        if (t != AFV_JP_KEY)
            return AFV_E_HTTP;
        if (afv_jp_str_is(p, "data")) {
            if ((rc = r->data(s, p, r->ud)))
                return rc;
            r->got = 1;
        } else if (afv_jp_str_is(p, "err")) {
            t = afv_jp_next(p);
            if (t == AFV_JP_STR && p->str_len) {
                afv_sync_log(s, "media: the server refused the step");
                afv_sync_say(s, "The server refused the media sync: %s", p->str);
                r->err = 1;
            } else if (t != AFV_JP_STR && t != AFV_JP_NULL) {
                return AFV_E_HTTP;
            }
        } else if (afv_jp_skip(p)) {
            return AFV_E_HTTP;
        }
    }
    return r->err ? AFV_E_SYNC_SERVER : r->got ? 0 : AFV_E_HTTP;
}

static int json_call(AfvSync *s, const char *method, AfvSyncBodyFn body, void *bud, DataFn data, void *dud)
{
    Result r = {data, dud, 0, 0};
    return afv_sync_call(s, method, body, bud, result_resp, &r, 4096);
}

/* ---------------- begin ---------------- */

static int begin_body(AfvSync *s, AfvSink *out, void *ud)
{
    (void)ud;
    afv_sink_puts(out, "{\"v\":");
    afv_sink_jstr(out, s->client, strlen(s->client));
    return afv_sink_puts(out, "}");
}

static int begin_data(AfvSync *s, AfvJp *p, void *ud)
{
    int64_t *usn = (int64_t *)ud;
    int got = 0;
    (void)s;
    if (afv_jp_next(p) != AFV_JP_OBJ)
        return AFV_E_HTTP;
    for (;;) {
        AfvJpTok t = afv_jp_next(p);
        if (t == AFV_JP_OBJ_END)
            return got ? 0 : AFV_E_HTTP;
        if (t != AFV_JP_KEY)
            return AFV_E_HTTP;
        if (afv_jp_str_is(p, "usn")) {
            if (afv_jp_next(p) != AFV_JP_NUM || afv_jp_int(p, usn))
                return AFV_E_HTTP;
            got = 1;
        } else if (afv_jp_skip(p)) { /* (sk: the host key again, for old clients) */
            return AFV_E_HTTP;
        }
    }
}

/* ---------------- the server's changes ---------------- */

typedef struct {
    AfvSync *s;
    AfvMedia *m;
    int download;
    int64_t last_usn;
    int n;
    /* the batch's files to fetch (download mode) */
    char (*fetch)[AFV_MEDIA_NAME_MAX + 1];
    int n_fetch;
    AfvMediaResult *res;
} Changes;

static int changes_body(AfvSync *s, AfvSink *out, void *ud)
{
    const Changes *ch = (const Changes *)ud;
    (void)s;
    afv_sink_puts(out, "{\"lastUsn\":");
    afv_sink_i64(out, ch->last_usn);
    return afv_sink_puts(out, "}");
}

/* rslib determine_required_change, one server entry (name, usn, sha1: "" deleted). */
static int apply_change(Changes *ch, const char *name, const char *rsha)
{
    AfvMedia *m = ch->m;
    sqlite3_stmt *st;
    char lsha[48] = "";
    int in_db = 0, pending = 0, local = 0, rc;
    if ((rc = m_prep(m, "SELECT sha1, dirty, local FROM media WHERE fname = ?1", &st)))
        return rc;
    sqlite3_bind_text(st, 1, name, -1, SQLITE_STATIC);
    if ((rc = sqlite3_step(st)) == SQLITE_ROW) {
        const char *h = (const char *)sqlite3_column_text(st, 0);
        in_db = 1;
        pending = sqlite3_column_int(st, 1);
        local = sqlite3_column_int(st, 2);
        if (h && strlen(h) < sizeof(lsha))
            memcpy(lsha, h, strlen(h) + 1);
    }
    sqlite3_finalize(st);
    if (rc != SQLITE_ROW && rc != SQLITE_DONE)
        return m_error(m, rc);
    if (!lsha[0] && !rsha[0]) { /* deleted on both sides */
        if (!in_db)
            return 0;
        goto remove;
    }
    if (!lsha[0]) /* added on the server, even over a local deletion: download (or record) */
        goto download;
    if (!rsha[0]) {
        if (pending)
            return 0; /* deleted on the server, added here: uploaded later */
        goto remove;
    }
    if (!strcmp(lsha, rsha)) {
        if (!pending)
            return 0;
        if ((rc = m_prep(m, "UPDATE media SET dirty = 0 WHERE fname = ?1", &st)))
            return rc;
        sqlite3_bind_text(st, 1, name, -1, SQLITE_STATIC);
        return m_done(m, st);
    }
download: /* the server's version wins */
    if (ch->download) {
        if (ch->n_fetch >= AFV_MEDIA_ZIP_FILES * 10)
            return AFV_E_SYNC_TOO_LARGE;
        memcpy(ch->fetch[ch->n_fetch++], name, strlen(name) + 1);
        return 0;
    }
    if ((rc = m_prep(m, "INSERT OR REPLACE INTO media (fname, sha1, local, dirty) VALUES (?1, ?2, 0, 0)", &st)))
        return rc;
    sqlite3_bind_text(st, 1, name, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 2, rsha, -1, SQLITE_STATIC);
    if (!(rc = m_done(m, st)))
        ch->res->recorded++;
    return rc;
remove:
    if (local) { /* the Vita's copy goes too, as rslib removes the file */
        char path[AFV_COL_PATH_MAX + AFV_MEDIA_NAME_MAX + 2];
        afv_snprintf(path, sizeof(path), "%s/%s", m->folder, name);
        if ((rc = ch->s->fs->remove(ch->s->fs->ud, path)))
            return rc;
    }
    if ((rc = m_prep(m, "DELETE FROM media WHERE fname = ?1", &st)))
        return rc;
    sqlite3_bind_text(st, 1, name, -1, SQLITE_STATIC);
    if (!(rc = m_done(m, st)))
        ch->res->removed++;
    return rc;
}

static int changes_data(AfvSync *s, AfvJp *p, void *ud)
{
    Changes *ch = (Changes *)ud;
    int more, rc;
    (void)s;
    if (afv_jp_next(p) != AFV_JP_ARR)
        return AFV_E_HTTP;
    while ((more = afv_jp_array_next(p)) == 1) {
        char name[AFV_MEDIA_NAME_MAX + 1], sha[48];
        int64_t usn;
        if (afv_jp_next(p) != AFV_JP_ARR || afv_jp_next(p) != AFV_JP_STR || p->trunc || !valid_name(p->str, p->str_len))
            return AFV_E_HTTP;
        memcpy(name, p->str, p->str_len + 1);
        if (afv_jp_next(p) != AFV_JP_NUM || afv_jp_int(p, &usn) || afv_jp_next(p) != AFV_JP_STR || p->str_len > 40)
            return AFV_E_HTTP;
        memcpy(sha, p->str, p->str_len + 1);
        if (afv_jp_next(p) != AFV_JP_ARR_END)
            return AFV_E_HTTP;
        if ((rc = apply_change(ch, name, sha)))
            return rc;
        ch->last_usn = usn;
        ch->n++;
    }
    return more < 0 ? AFV_E_HTTP : 0;
}

/* ---------------- downloadFiles: the zip, read as it streams ---------------- */

typedef struct {
    const char *const *names;
    int n;
} Files;

static int files_body(AfvSync *s, AfvSink *out, void *ud)
{
    const Changes *ch = (const Changes *)ud;
    (void)s;
    afv_sink_puts(out, "{\"files\":[");
    for (int i = 0; i < ch->n_fetch; i++) {
        if (i)
            afv_sink_put(out, ",", 1);
        afv_sink_jstr(out, ch->fetch[i], strlen(ch->fetch[i]));
    }
    return afv_sink_puts(out, "]}");
}

static int read_full(AfvSync *s, uint8_t *p, size_t n)
{
    while (n) {
        int k = afv_zstdr_read(&s->zr, p, n);
        if (k <= 0)
            return k < 0 ? k : AFV_E_HTTP;
        p += k;
        n -= (size_t)k;
    }
    return 0;
}

static unsigned le16(const uint8_t *p)
{
    return (unsigned)p[0] | (unsigned)p[1] << 8;
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* rslib zip_files_for_download: stored entries "0".."n-1", then "_meta" ({"0": name, ...}). */
static int download_batch(AfvSync *s, AfvMedia *m, Changes *ch)
{
    const AfvSyncFs *fs = s->fs;
    size_t mark = afv_arena_mark(s->a);
    uint8_t *buf = (uint8_t *)afv_arena_alloc(s->a, BUF), hdr[30];
    char *meta = (char *)afv_arena_alloc(s->a, META_MAX);
    char sha[AFV_MEDIA_ZIP_FILES][41];
    int got = 0, rc = 0, have_meta = 0;
    if (!buf || !meta)
        return AFV_E_SYNC_TOO_LARGE;
    if ((rc = afv_sync_req_start(s, "msync/downloadFiles", -1)) || (rc = files_body(s, &s->body, ch)) ||
        (rc = afv_sync_req_end(s)) || (rc = afv_sync_resp_start(s))) {
        afv_arena_release(s->a, mark);
        return rc;
    }
    for (;;) {
        char name[32], tmp[AFV_COL_PATH_MAX + 48];
        uint32_t csize, usize, crc, left;
        unsigned nlen, xlen, idx = 0;
        br_sha1_context h;
        uint32_t c32 = 0;
        void *fh = NULL;
        if ((rc = read_full(s, hdr, 4)))
            break;
        if (le32(hdr) == 0x02014B50u || le32(hdr) == 0x06054B50u) /* the central directory: done */
            break;
        if (le32(hdr) != 0x04034B50u || (rc = read_full(s, hdr + 4, 26))) {
            rc = rc ? rc : AFV_E_HTTP;
            break;
        }
        crc = le32(hdr + 14);
        csize = le32(hdr + 18);
        usize = le32(hdr + 22);
        nlen = le16(hdr + 26);
        xlen = le16(hdr + 28);
        if (le16(hdr + 8) != 0 || (le16(hdr + 6) & 8) || csize != usize || nlen >= sizeof(name) || xlen > BUF ||
            csize > AFV_MEDIA_FILE_MAX) {
            rc = AFV_E_HTTP; /* not stored, a data descriptor, or a name not "N" or "_meta" */
            break;
        }
        if ((rc = read_full(s, (uint8_t *)name, nlen)) || (rc = read_full(s, buf, xlen)))
            break;
        name[nlen] = '\0';
        if (!strcmp(name, "_meta")) {
            if (csize >= META_MAX || (rc = read_full(s, (uint8_t *)meta, csize))) {
                rc = rc ? rc : AFV_E_SYNC_TOO_LARGE;
                break;
            }
            meta[csize] = '\0';
            have_meta = 1;
            if (afv_crc32(0, meta, csize) != crc) {
                rc = AFV_E_HTTP;
                break;
            }
            continue;
        }
        for (unsigned i = 0; i < nlen; i++) {
            if (name[i] < '0' || name[i] > '9' || nlen > 3) {
                rc = AFV_E_HTTP;
                break;
            }
            idx = idx * 10 + (unsigned)(name[i] - '0');
        }
        if (rc || idx != (unsigned)got || got >= AFV_MEDIA_ZIP_FILES) {
            rc = AFV_E_HTTP;
            break;
        }
        /* the file into <folder>/.afv_dl_<idx> as it streams, its CRC-32 and SHA-1 on the way */
        afv_snprintf(tmp, sizeof(tmp), "%s/.afv_dl_%u", m->folder, idx);
        if ((rc = fs->open(fs->ud, tmp, 'w', &fh)))
            break;
        br_sha1_init(&h);
        for (left = csize; left && !rc;) {
            uint32_t k = left < BUF ? left : BUF;
            if (!(rc = read_full(s, buf, k))) {
                c32 = afv_crc32(c32, buf, k);
                br_sha1_update(&h, buf, k);
                rc = fs->write(fs->ud, fh, buf, k);
                left -= k;
            }
        }
        {
            int k = fs->close(fs->ud, fh, !rc);
            if (!rc)
                rc = k;
        }
        if (!rc && c32 != crc)
            rc = AFV_E_HTTP;
        if (rc)
            break;
        {
            uint8_t d[20];
            br_sha1_out(&h, d);
            hex_of(d, 20, sha[got]);
        }
        got++;
        if (afv_sync_stopped(s)) {
            rc = AFV_E_CANCELLED;
            break;
        }
    }
    if (!rc)
        rc = afv_sync_resp_end(s);
    else
        afv_sync_disconnect(s);
    /* the _meta map: each temporary file to its name, recorded */
    if (!rc && !have_meta)
        rc = AFV_E_HTTP;
    if (!rc) {
        AfvJp p;
        char str[AFV_MEDIA_NAME_MAX + 8];
        afv_jp_init_mem(&p, meta, strlen(meta), str, sizeof(str));
        if (afv_jp_next(&p) != AFV_JP_OBJ)
            rc = AFV_E_HTTP;
        while (!rc) {
            AfvJpTok t = afv_jp_next(&p);
            int64_t idx;
            char tmp[AFV_COL_PATH_MAX + 48], path[AFV_COL_PATH_MAX + AFV_MEDIA_NAME_MAX + 2];
            sqlite3_stmt *st;
            if (t == AFV_JP_OBJ_END)
                break;
            if (t != AFV_JP_KEY || afv_jp_int(&p, &idx) || idx < 0 || idx >= got || afv_jp_next(&p) != AFV_JP_STR ||
                p.trunc || !valid_name(p.str, p.str_len)) {
                rc = AFV_E_HTTP;
                break;
            }
            afv_snprintf(tmp, sizeof(tmp), "%s/.afv_dl_%d", m->folder, (int)idx);
            afv_snprintf(path, sizeof(path), "%s/%s", m->folder, p.str);
            if ((rc = fs->remove(fs->ud, path)) || (rc = fs->rename(fs->ud, tmp, path)))
                break;
            if ((rc = m_prep(m, "INSERT OR REPLACE INTO media (fname, sha1, local, dirty) VALUES (?1, ?2, 1, 0)", &st)))
                break;
            sqlite3_bind_text(st, 1, p.str, -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 2, sha[idx], 40, SQLITE_TRANSIENT);
            if ((rc = m_done(m, st)))
                break;
            ch->res->downloaded++;
        }
    }
    for (int i = 0; i < got; i++) { /* (whatever is left over) */
        char tmp[AFV_COL_PATH_MAX + 48];
        afv_snprintf(tmp, sizeof(tmp), "%s/.afv_dl_%d", m->folder, i);
        fs->remove(fs->ud, tmp);
    }
    afv_arena_release(s->a, mark);
    return rc;
}

/* ---------------- uploadChanges: our files, zipped as the request streams ---------------- */

typedef struct {
    char name[AFV_MEDIA_NAME_MAX + 1];
    int deletion;
    uint32_t size, crc;
} Up;

static void put16(uint8_t *p, unsigned v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

/* One stored entry's local header (APPNOTE 4.3.7), its CRC-32 and size known before its bytes. */
static void local_header(AfvSink *out, const char *name, uint32_t crc, uint32_t size)
{
    uint8_t h[30];
    memset(h, 0, sizeof(h));
    put32(h, 0x04034B50u);
    put16(h + 4, 10);
    put32(h + 14, crc);
    put32(h + 18, size);
    put32(h + 22, size);
    put16(h + 26, (unsigned)strlen(name));
    afv_sink_put(out, h, sizeof(h));
    afv_sink_puts(out, name);
}

static void central_header(AfvSink *out, const char *name, uint32_t crc, uint32_t size, uint32_t offset)
{
    uint8_t h[46];
    memset(h, 0, sizeof(h));
    put32(h, 0x02014B50u);
    put16(h + 4, 10);
    put16(h + 6, 10);
    put32(h + 16, crc);
    put32(h + 20, size);
    put32(h + 24, size);
    put16(h + 28, (unsigned)strlen(name));
    put32(h + 42, offset);
    afv_sink_put(out, h, sizeof(h));
    afv_sink_puts(out, name);
}

static int file_crc(const AfvSyncFs *fs, const char *path, uint8_t *buf, uint32_t *crc, uint32_t *size)
{
    void *fh;
    int k, rc = fs->open(fs->ud, path, 'r', &fh);
    uint64_t total = 0;
    if (rc)
        return rc;
    *crc = 0;
    while ((k = fs->read(fs->ud, fh, buf, BUF)) > 0) {
        *crc = afv_crc32(*crc, buf, (size_t)k);
        total += (uint64_t)k;
        if (total > AFV_MEDIA_FILE_MAX)
            break;
    }
    fs->close(fs->ud, fh, 0);
    if (k < 0 || total > AFV_MEDIA_FILE_MAX)
        return AFV_E_SYNC_LOCAL;
    *size = (uint32_t)total;
    return 0;
}

typedef struct {
    int processed;
    int64_t usn;
} UpResult;

static int upload_data(AfvSync *s, AfvJp *p, void *ud)
{
    UpResult *u = (UpResult *)ud;
    int64_t v;
    (void)s;
    if (afv_jp_next(p) != AFV_JP_ARR || afv_jp_next(p) != AFV_JP_NUM || afv_jp_int(p, &v))
        return AFV_E_HTTP;
    u->processed = (int)v;
    if (afv_jp_next(p) != AFV_JP_NUM || afv_jp_int(p, &u->usn) || afv_jp_next(p) != AFV_JP_ARR_END)
        return AFV_E_HTTP;
    return 0;
}

static int upload_batch(AfvSync *s, AfvMedia *m, AfvMediaResult *res, int *any)
{
    const AfvSyncFs *fs = s->fs;
    size_t mark = afv_arena_mark(s->a);
    Up *up = (Up *)afv_arena_alloc(s->a, sizeof(Up) * AFV_MEDIA_ZIP_FILES);
    uint8_t *buf = (uint8_t *)afv_arena_alloc(s->a, BUF);
    sqlite3_stmt *st;
    uint32_t offsets[AFV_MEDIA_ZIP_FILES + 1], at = 0, meta_crc, meta_len;
    uint64_t body = 0, bytes = 0;
    int n = 0, rc, files = 0;
    AfvArenaSink meta;
    UpResult ur = {0, 0};
    Result r = {upload_data, &ur, 0, 0};
    *any = 0;
    if (!up || !buf)
        return AFV_E_SYNC_TOO_LARGE;
    if ((rc = m_prep(m, "SELECT fname, sha1 FROM media WHERE dirty = 1 ORDER BY fname LIMIT 25", &st))) {
        afv_arena_release(s->a, mark);
        return rc;
    }
    while ((rc = sqlite3_step(st)) == SQLITE_ROW && bytes <= AFV_MEDIA_ZIP_BYTES) {
        const char *name = (const char *)sqlite3_column_text(st, 0);
        char path[AFV_COL_PATH_MAX + AFV_MEDIA_NAME_MAX + 2];
        if (!name || strlen(name) > AFV_MEDIA_NAME_MAX)
            continue;
        memcpy(up[n].name, name, strlen(name) + 1);
        up[n].deletion = sqlite3_column_type(st, 1) == SQLITE_NULL;
        if (!up[n].deletion) {
            afv_snprintf(path, sizeof(path), "%s/%s", m->folder, name);
            if (file_crc(fs, path, buf, &up[n].crc, &up[n].size) || !up[n].size) {
                afv_sync_log(s, "media: a file to upload is missing or empty: left out");
                continue; /* (rslib drops such an entry) */
            }
            bytes += up[n].size;
        }
        n++;
    }
    sqlite3_finalize(st);
    if (rc != SQLITE_ROW && rc != SQLITE_DONE) {
        afv_arena_release(s->a, mark);
        return m_error(m, rc);
    }
    if (!n) {
        afv_arena_release(s->a, mark);
        return 0;
    }
    *any = 1;
    /* _meta: [[name, "N" or null], ...] (rslib UploadEntry) */
    afv_arena_sink_init(&meta, s->a, META_MAX * 2);
    afv_sink_put(&meta.sink, "[", 1);
    for (int i = 0, k = 0; i < n; i++) {
        char idx[16];
        if (i)
            afv_sink_put(&meta.sink, ",", 1);
        afv_sink_put(&meta.sink, "[", 1);
        afv_sink_jstr(&meta.sink, up[i].name, strlen(up[i].name));
        if (up[i].deletion) {
            afv_sink_puts(&meta.sink, ",null]");
        } else {
            afv_snprintf(idx, sizeof(idx), ",\"%d\"]", k++);
            afv_sink_puts(&meta.sink, idx);
        }
    }
    afv_sink_put(&meta.sink, "]", 1);
    if (meta.sink.err) {
        afv_arena_release(s->a, mark);
        return meta.sink.err;
    }
    meta_len = (uint32_t)meta.len;
    meta_crc = afv_crc32(0, meta.data, meta.len);
    /* the zip's size, for its Content-Length: each stored entry and its central record */
    for (int i = 0, k = 0; i < n; i++) {
        char name[16];
        if (up[i].deletion)
            continue;
        afv_snprintf(name, sizeof(name), "%d", k++);
        body += 30 + strlen(name) + up[i].size + 46 + strlen(name);
    }
    body += 30 + 5 + meta_len + 46 + 5 + 22;
    rc = afv_sync_req_start(s, "msync/uploadChanges", (int64_t)body);
    for (int i = 0, k = 0; !rc && i < n; i++) {
        char name[16], path[AFV_COL_PATH_MAX + AFV_MEDIA_NAME_MAX + 2];
        void *fh;
        uint32_t sent = 0;
        int got;
        if (up[i].deletion)
            continue;
        afv_snprintf(name, sizeof(name), "%d", k);
        offsets[k++] = at;
        local_header(&s->body, name, up[i].crc, up[i].size);
        at += 30 + (uint32_t)strlen(name);
        afv_snprintf(path, sizeof(path), "%s/%s", m->folder, up[i].name);
        if ((rc = fs->open(fs->ud, path, 'r', &fh)))
            break;
        while ((got = fs->read(fs->ud, fh, buf, BUF)) > 0 && sent + (uint32_t)got <= up[i].size) {
            afv_sink_put(&s->body, buf, (size_t)got);
            sent += (uint32_t)got;
        }
        fs->close(fs->ud, fh, 0);
        if (got < 0 || sent != up[i].size)
            rc = AFV_E_SYNC_LOCAL; /* (the file changed since its CRC) */
        at += sent;
        files++;
        if (!rc)
            rc = s->body.err;
    }
    if (!rc) {
        uint32_t cd, meta_at = at;
        uint8_t end[22];
        local_header(&s->body, "_meta", meta_crc, meta_len);
        afv_sink_put(&s->body, meta.data, meta.len);
        at += 30 + 5 + meta_len;
        cd = at;
        for (int i = 0, k = 0; i < n; i++) {
            char name[16];
            if (up[i].deletion)
                continue;
            afv_snprintf(name, sizeof(name), "%d", k);
            central_header(&s->body, name, up[i].crc, up[i].size, offsets[k++]);
            at += 46 + (uint32_t)strlen(name);
        }
        central_header(&s->body, "_meta", meta_crc, meta_len, meta_at);
        at += 46 + 5;
        memset(end, 0, sizeof(end));
        put32(end, 0x06054B50u);
        put16(end + 8, (unsigned)files + 1);
        put16(end + 10, (unsigned)files + 1);
        put32(end + 12, at - cd);
        put32(end + 16, cd);
        afv_sink_put(&s->body, end, sizeof(end));
        rc = s->body.err;
    }
    if (!rc)
        rc = afv_sync_req_end(s);
    if (!rc && (rc = afv_sync_resp_start(s)) == 0) {
        /* the reply is JSON: parsed with the engine's parser over the decoded body */
        uint8_t *in = (uint8_t *)afv_arena_alloc(s->a, 4096);
        char *str = (char *)afv_arena_alloc(s->a, 1024);
        AfvJp p;
        if (!in || !str) {
            afv_sync_disconnect(s);
            rc = AFV_E_SYNC_TOO_LARGE;
        } else {
            afv_jp_init(&p, afv_zstdr_source, &s->zr, in, 4096, str, 1024);
            rc = result_resp(s, &p, &r);
            if (!rc && afv_jp_next(&p) != AFV_JP_EOF)
                rc = AFV_E_HTTP;
            if (!rc)
                rc = afv_sync_resp_end(s);
            else
                afv_sync_disconnect(s);
        }
    } else if (rc) {
        afv_sync_disconnect(s);
    }
    /* rslib: the first `processed` entries are clean; the usn moves on when it is ours + them */
    if (!rc) {
        int64_t last;
        sqlite3_stmt *clean;
        if (ur.processed < 0 || ur.processed > n)
            rc = AFV_E_HTTP;
        if (!rc && !(rc = m_prep(m, "UPDATE media SET dirty = 0 WHERE fname = ?1", &clean))) {
            for (int i = 0; i < ur.processed && !rc; i++) {
                sqlite3_bind_text(clean, 1, up[i].name, -1, SQLITE_STATIC);
                rc = sqlite3_step(clean) == SQLITE_DONE ? 0 : m_error(m, SQLITE_ERROR);
                sqlite3_reset(clean);
                if (up[i].deletion)
                    res->deleted_up++;
                else
                    res->uploaded++;
            }
            sqlite3_finalize(clean);
        }
        if (!rc && !(rc = get_usn(m, &last)) && last + ur.processed == ur.usn)
            rc = set_usn(m, ur.usn);
        if (!rc && ur.processed < n)
            afv_sync_log(s, "media: the server took %d of %d", ur.processed, n);
    }
    afv_arena_release(s->a, mark);
    return rc;
}

/* ---------------- the sync (rslib MediaSyncer::sync_inner) ---------------- */

static int sanity_body(AfvSync *s, AfvSink *out, void *ud)
{
    (void)s;
    afv_sink_puts(out, "{\"local\":");
    afv_sink_i64(out, *(const int64_t *)ud);
    return afv_sink_puts(out, "}");
}

static int sanity_data(AfvSync *s, AfvJp *p, void *ud)
{
    (void)s;
    if (afv_jp_next(p) != AFV_JP_STR)
        return AFV_E_HTTP;
    *(int *)ud = afv_jp_str_is(p, "OK");
    return 0;
}

int afv_media_sync(AfvSync *s, AfvMedia *m, int64_t server_usn, int download, AfvMediaResult *r)
{
    size_t mark = afv_arena_mark(s->a);
    Changes ch;
    int64_t last, count;
    int rc, acted = 0, any, ok = 0;
    memset(r, 0, sizeof(*r));
    afv_sync_progress(s, AFV_SYNC_P_MEDIA, 0, 0);
    if ((rc = get_usn(m, &last)))
        return rc;
    if (server_usn < 0 && (rc = json_call(s, "msync/begin", begin_body, NULL, begin_data, &server_usn)))
        return rc;
    r->server_usn = server_usn;
    memset(&ch, 0, sizeof(ch));
    ch.s = s;
    ch.m = m;
    ch.download = download;
    ch.res = r;
    ch.last_usn = last;
    if (download && !(ch.fetch = afv_arena_alloc(s->a, sizeof(*ch.fetch) * AFV_MEDIA_ZIP_FILES * 10)))
        return AFV_E_SYNC_TOO_LARGE;
    /* the server's changes, a batch at a time; each batch's state committed with its usn */
    while (!rc && last != server_usn) {
        ch.n = 0;
        ch.n_fetch = 0;
        if ((rc = m_exec(m, "BEGIN IMMEDIATE")))
            break;
        rc = json_call(s, "msync/mediaChanges", changes_body, &ch, changes_data, &ch);
        if (!rc && !ch.n) {
            m_exec(m, "ROLLBACK");
            break;
        }
        while (!rc && ch.n_fetch) { /* the download mode's files, 25 to a zip */
            Changes part = ch;
            int k = ch.n_fetch < AFV_MEDIA_ZIP_FILES ? ch.n_fetch : AFV_MEDIA_ZIP_FILES;
            part.n_fetch = k;
            rc = download_batch(s, m, &part);
            if (!rc) {
                memmove(ch.fetch, ch.fetch + k, sizeof(*ch.fetch) * (size_t)(ch.n_fetch - k));
                ch.n_fetch -= k;
            }
            afv_sync_progress(s, AFV_SYNC_P_MEDIA, (uint64_t)(r->downloaded + r->recorded), 0);
        }
        if (!rc)
            rc = set_usn(m, ch.last_usn);
        if (!rc)
            rc = m_exec(m, "COMMIT");
        if (rc)
            m_exec(m, "ROLLBACK");
        last = ch.last_usn;
        acted = 1;
        if (!rc && afv_sync_stopped(s))
            rc = AFV_E_CANCELLED;
    }
    /* our files */
    while (!rc) {
        if ((rc = upload_batch(s, m, r, &any)) || !any)
            break;
        acted = 1;
        afv_sync_progress(s, AFV_SYNC_P_MEDIA, (uint64_t)(r->downloaded + r->recorded + r->uploaded), 0);
        if (afv_sync_stopped(s))
            rc = AFV_E_CANCELLED;
    }
    /* mediaSanity: the server's file count against ours */
    if (!rc && acted) {
        if (!(rc = afv_media_count(m, &count)))
            rc = json_call(s, "msync/mediaSanity", sanity_body, &count, sanity_data, &ok);
        if (!rc && !ok) {
            /* rslib force_resync: the next media sync starts from the beginning */
            afv_sync_log(s, "media: the sanity check failed: the next media sync starts over");
            m_exec(m, "DELETE FROM media WHERE local = 0; UPDATE media SET dirty = 1; UPDATE meta SET last_usn = 0");
            afv_sync_say(s, "The media check failed: sync again to send and record the media afresh.");
            rc = AFV_E_SYNC_STATE;
        }
    }
    afv_sync_log(s, "media: %d uploaded, %d downloaded, %d recorded, %d removed%s", r->uploaded, r->downloaded,
                 r->recorded, r->removed, rc ? " (stopped)" : "");
    afv_arena_release(s->a, mark);
    return rc;
}
