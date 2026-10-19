/* The duplicate index of the collection for every client that asks (index_rslib.h). */
#include "index_rslib.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "afv_index.h"
#include "errors.h"

#define CLIENTS_MAX 64 /* requests one sync handles (more are logged and left for the next one) */

/* ---------------- the collection pushed to a build (afv_index.h) ---------------- */

typedef struct {
    AfvIndexBuild *b;
    int64_t ntid;
    int err;
} Push;

static int push_notetype(void *user, int64_t id, const char *name, const char *field_names)
{
    Push *p = (Push *)user;
    if (afv_index_notetype(p->b, id, name, field_names) < 0) {
        p->err = AFV_E_SYNC_LOCAL;
        return 1;
    }
    return 0;
}

static int push_note(void *user, int64_t nid, const char *guid, const char *flds, size_t len)
{
    Push *p = (Push *)user;
    (void)nid, (void)guid;
    if (afv_index_note(p->b, p->ntid, flds, len) < 0) {
        p->err = AFV_E_SYNC_LOCAL;
        return 1;
    }
    return 0;
}

/* One pass: the note types (the first pass only), then the notes of each type the index takes. */
static int push_pass(rsl_ctx *ctx, AfvIndexBuild *b, int first)
{
    Push p;
    int64_t id;
    memset(&p, 0, sizeof(p));
    p.b = b;
    if (first && (rsl_notetypes_foreach(ctx, push_notetype, &p) != RSL_OK || p.err))
        return AFV_E_SYNC_LOCAL;
    for (int i = 0; afv_index_indexed(b, i, &id); i++) {
        p.ntid = id;
        if (rsl_notes_foreach(ctx, id, push_note, &p) != RSL_OK || p.err)
            return AFV_E_SYNC_LOCAL;
    }
    return 0;
}

/* ---------------- the index's file calls over AfvFs ---------------- */

typedef struct {
    const AfvFs *fs;
    const char *dir;
    void *fh[4];
    void *rfh;
} Ifs;

static int i_create(void *ud, const char *path)
{
    Ifs *c = (Ifs *)ud;
    for (int i = 0; i < 4; i++)
        if (!c->fh[i])
            return c->fs->open(c->fs->ud, path, 'w', &c->fh[i]) ? AFV_E_SYNC_LOCAL : i;
    return AFV_E_SYNC_LOCAL;
}

static int i_write(void *ud, int h, uint64_t off, const void *p, size_t n)
{
    Ifs *c = (Ifs *)ud;
    if (h < 0 || h >= 4 || !c->fh[h] || c->fs->seek(c->fs->ud, c->fh[h], off))
        return AFV_E_SYNC_LOCAL;
    return c->fs->write(c->fs->ud, c->fh[h], p, n);
}

static int i_flush(void *ud, int h)
{
    (void)ud, (void)h;
    return 0; /* (AfvFs flushes in close, which a publish calls next) */
}

static int i_close(void *ud, int h)
{
    Ifs *c = (Ifs *)ud;
    int rc;
    if (h < 0 || h >= 4 || !c->fh[h])
        return AFV_E_SYNC_LOCAL;
    rc = c->fs->close(c->fs->ud, c->fh[h], 1);
    c->fh[h] = NULL;
    return rc;
}

static int i_read(void *ctx, uint64_t off, void *dst, size_t n)
{
    Ifs *c = (Ifs *)ctx;
    char *d = (char *)dst;
    if (!c->rfh || c->fs->seek(c->fs->ud, c->rfh, off))
        return -1;
    while (n) {
        int k = c->fs->read(c->fs->ud, c->rfh, d, n);
        if (k <= 0)
            return -1;
        d += k;
        n -= (size_t)k;
    }
    return 0;
}

static int i_open_read(void *ud, const char *path, AfvIndexFile *f)
{
    Ifs *c = (Ifs *)ud;
    uint64_t size;
    if (c->rfh || c->fs->size(c->fs->ud, path, &size) || c->fs->open(c->fs->ud, path, 'r', &c->rfh)) {
        c->rfh = c->rfh ? c->rfh : NULL;
        return AFV_E_SYNC_LOCAL;
    }
    f->ctx = c;
    f->size = size;
    f->read = i_read;
    return 0;
}

static void i_close_read(void *ud, AfvIndexFile *f)
{
    Ifs *c = (Ifs *)ud;
    (void)f;
    if (c->rfh)
        c->fs->close(c->fs->ud, c->rfh, 0);
    c->rfh = NULL;
}

static int i_exists(void *ud, const char *path)
{
    Ifs *c = (Ifs *)ud;
    uint64_t size;
    return c->fs->size(c->fs->ud, path, &size) == 0 ? 1 : 0;
}

static int i_remove(void *ud, const char *path)
{
    Ifs *c = (Ifs *)ud;
    return c->fs->remove(c->fs->ud, path);
}

static int i_rename(void *ud, const char *from, const char *to)
{
    Ifs *c = (Ifs *)ud;
    return c->fs->rename(c->fs->ud, from, to);
}

static int i_sync(void *ud)
{
    Ifs *c = (Ifs *)ud;
    return c->fs->sync(c->fs->ud, c->dir);
}

/* ---------------- the requests ---------------- */

typedef struct {
    AfvArena *a;
    char *names[CLIENTS_MAX];
    int n, over;
} Clients;

static int on_entry(void *ctx, const char *name, int is_dir)
{
    Clients *c = (Clients *)ctx;
    static const char suffix[] = ".request.json";
    size_t n = strlen(name), sl = sizeof(suffix) - 1, cl;
    char client[AFV_INDEX_CLIENT_MAX + 1];
    if (is_dir)
        return 0;
    if (n > 4 && !strcmp(name + n - 4, ".old")) /* (only the .old of a request: a writer between its steps) */
        n -= 4;
    if (n <= sl || memcmp(name + n - sl, suffix, sl))
        return 0;
    cl = n - sl;
    if (cl > AFV_INDEX_CLIENT_MAX)
        return 0;
    memcpy(client, name, cl);
    client[cl] = '\0';
    if (!afv_index_client_ok(client))
        return 0;
    for (int i = 0; i < c->n; i++)
        if (!strcmp(c->names[i], client))
            return 0;
    if (c->n >= CLIENTS_MAX) {
        c->over++;
        return 0;
    }
    if (!(c->names[c->n] = afv_arena_strndup(c->a, client, cl)))
        return AFV_E_OOM;
    c->n++;
    return 0;
}

static void say(void (*log)(void *, const char *), void *ud, const char *fmt, ...)
{
    char line[200];
    va_list ap;
    if (!log)
        return;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    log(ud, line);
}

/* An index already built from this collection state for this request (its header: magic, version,
 * col.mod, the request's hash): left as it is (audit-afv-deep N6: no rebuild after a sync that changed
 * nothing). */
static uint64_t le64(const unsigned char *p)
{
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--)
        v = (v << 8) | p[i];
    return v;
}

static int index_current(const AfvFs *fs, const char *dir, const char *client, int64_t mod_ms, uint64_t req_hash)
{
    char p[AFV_PATH_MAX];
    unsigned char h[AFV_INDEX_HEADER];
    void *fh;
    size_t got = 0;
    int k = 0;
    if (!mod_ms || snprintf(p, sizeof(p), "%s/%s.idx", dir, client) >= (int)sizeof(p) || fs->open(fs->ud, p, 'r', &fh))
        return 0;
    while (got < sizeof(h) && (k = fs->read(fs->ud, fh, h + got, sizeof(h) - got)) > 0)
        got += (size_t)k;
    fs->close(fs->ud, fh, 0);
    return got == sizeof(h) && !memcmp(h + AFV_INDEX_H_MAGIC, "AFVINDEX", 8) && h[AFV_INDEX_H_VERSION] == AFV_INDEX_VERSION &&
           le64(h + AFV_INDEX_H_SOURCE) == (uint64_t)mod_ms && le64(h + AFV_INDEX_H_REQUEST) == req_hash;
}

/* The Self-test page's dry run: a sink that keeps nothing. */
static int null_write(void *ud, uint64_t off, const void *p, size_t n)
{
    (void)ud, (void)off, (void)p, (void)n;
    return 0;
}

static int index_all(rsl_ctx *ctx, const AfvFs *fs, const char *root, AfvArena *a, int64_t mod_ms, int64_t now_ms,
                     int64_t notes, void (*log)(void *ud, const char *line), void *log_ud, AfvIndexRun *run, int dry);

int afv_index_rslib(rsl_ctx *ctx, const AfvFs *fs, const char *root, AfvArena *a, int64_t mod_ms, int64_t now_ms,
                    int64_t notes, void (*log)(void *ud, const char *line), void *log_ud, AfvIndexRun *run)
{
    return index_all(ctx, fs, root, a, mod_ms, now_ms, notes, log, log_ud, run, 0);
}

int afv_index_rslib_dry(rsl_ctx *ctx, const AfvFs *fs, const char *root, AfvArena *a, int64_t notes, AfvIndexRun *run)
{
    return index_all(ctx, fs, root, a, 0, 0, notes, NULL, NULL, run, 1);
}

static int index_all(rsl_ctx *ctx, const AfvFs *fs, const char *root, AfvArena *a, int64_t mod_ms, int64_t now_ms,
                     int64_t notes, void (*log)(void *ud, const char *line), void *log_ud, AfvIndexRun *run, int dry)
{
    size_t mark = afv_arena_mark(a);
    char dir[AFV_PATH_MAX];
    Clients cl;
    int rc = 0;
    memset(run, 0, sizeof(*run));
    memset(&cl, 0, sizeof(cl));
    cl.a = a;
    if (snprintf(dir, sizeof(dir), "%s/index", root) >= (int)sizeof(dir))
        return AFV_E_SYNC_LOCAL;
    if ((rc = fs->list(fs->ud, dir, on_entry, &cl)) || !cl.n) {
        afv_arena_release(a, mark);
        return rc;
    }
    run->requests = cl.n;
    if (cl.over)
        say(log, log_ud, "index: %d more requests than one sync takes wait for the next", cl.over);
    for (int i = 0; i < cl.n; i++) { /* (one client's failure leaves it its old index, and the others go on) */
        size_t m2 = afv_arena_mark(a), len, mem_size;
        char req_path[AFV_PATH_MAX], *json;
        AfvIndexRequest req;
        AfvIndexParams params;
        AfvIndexStats stats;
        AfvIndexBuild *b;
        Ifs ifs;
        AfvIndexFs ifs_calls = {&ifs, i_create, i_write, i_flush, i_close, i_open_read, i_close_read, i_exists,
                                i_remove, i_rename, i_sync};
        void *mem;
        int prc;
        if (snprintf(req_path, sizeof(req_path), "%s/%s.request.json", dir, cl.names[i]) >= (int)sizeof(req_path) ||
            afv_fs_read_shared(fs, a, req_path, AFV_INDEX_REQUEST_MAX, &json, &len) ||
            afv_index_request_parse(json, len, &req)) {
            say(log, log_ud, "index: a request that is not valid is skipped");
            afv_arena_release(a, m2);
            continue;
        }
        if (!dry && index_current(fs, dir, cl.names[i], mod_ms, afv_index_request_hash(&req))) {
            run->published++;
            say(log, log_ud, "index: up to date, left as it is");
            afv_arena_release(a, m2);
            continue;
        }
        mem_size = afv_arena_free(a);
        mem_size = mem_size > 65536u ? (mem_size - 65536u) & ~(size_t)7 : 0;
        if (notes >= 0 && notes < (int64_t)UINT32_MAX && afv_index_mem_for((uint32_t)notes) < mem_size)
            mem_size = (afv_index_mem_for((uint32_t)notes) + 7u) & ~(size_t)7; /* (one pass for every note) */
        if (mem_size < afv_index_min_mem() || !(mem = afv_arena_alloc(a, mem_size))) {
            say(log, log_ud, "index: not enough memory to build an index");
            afv_arena_release(a, m2);
            rc = AFV_E_OOM;
            break;
        }
        memset(&params, 0, sizeof(params));
        params.request = &req;
        params.source_mod_ms = (uint64_t)mod_ms;
        params.built_ms = (uint64_t)now_ms;
        memset(&ifs, 0, sizeof(ifs));
        ifs.fs = fs;
        ifs.dir = dir;
        if (!dry)
            fs->mkdir(fs->ud, dir);
        memset(&stats, 0, sizeof(stats));
        if (dry) {
            static const AfvIndexSink none = {NULL, null_write};
            b = afv_index_begin(mem, mem_size, &params, &none);
        } else {
            b = afv_index_publish_begin(mem, mem_size, &params, &ifs_calls, dir, cl.names[i]);
        }
        if (!b) {
            prc = AFV_E_SYNC_LOCAL;
        } else {
            int first = 1;
            do {
                if ((prc = push_pass(ctx, b, first))) {
                    afv_index_abort(b);
                    break;
                }
                first = 0;
            } while ((prc = afv_index_end_pass(b, 0, &stats)) == AFV_INDEX_AGAIN);
        }
        for (int h = 0; h < 4; h++) /* (a build that stopped midway) */
            if (ifs.fh[h])
                fs->close(fs->ud, ifs.fh[h], 0);
        if (ifs.rfh)
            fs->close(fs->ud, ifs.rfh, 0);
        if (prc) {
            say(log, log_ud, "index: an index could not be written (%d)", prc);
            rc = prc == AFV_E_OOM ? AFV_E_OOM : AFV_E_SYNC_LOCAL;
        } else {
            run->published++;
            run->keys += stats.keys;
            say(log, log_ud, "index: %u notes read, %u keys, %u passes%s", stats.notes, stats.keys, stats.passes,
                stats.exact ? "" : " (not exact: see the header's counts)");
        }
        afv_arena_release(a, m2);
    }
    afv_arena_release(a, mark);
    return rc;
}
