#include "col.h"

#include <stdlib.h>
#include <string.h>

#include "bearssl.h"
#include "errors.h"
#include "port.h"
#include "sqlite3.h"

#define KEY_MAX 1024
#define STAGE_NOTETYPE AFV_COL_NOTETYPES
#define OBJECTS_MAX 32768 /* note types, decks or deck options in one column */

/* ---------------- SQLite ---------------- */

int afv_col_global_init(void *heap, size_t heap_size)
{
    int rc = sqlite3_config(SQLITE_CONFIG_HEAP, heap, (int)heap_size, 64);
    if (rc == SQLITE_OK)
        rc = sqlite3_config(SQLITE_CONFIG_MEMSTATUS, 1); /* the high-water mark, for the log */
    if (rc == SQLITE_OK)
        rc = sqlite3_config(SQLITE_CONFIG_LOOKASIDE, 256, 32);
    if (rc == SQLITE_OK)
        rc = sqlite3_initialize();
    return rc == SQLITE_OK ? 0 : AFV_E_SYNC_LOCAL;
}

void afv_col_heap(int64_t *used, int64_t *peak, int reset)
{
    sqlite3_int64 cur = 0, hi = 0;
    sqlite3_status64(SQLITE_STATUS_MEMORY_USED, &cur, &hi, reset);
    *used = cur;
    *peak = hi;
}

static int db_error(AfvCol *c, int rc)
{
    afv_snprintf(c->err, sizeof(c->err), "%s (%d)", c->db ? sqlite3_errmsg(c->db) : "no database", rc);
    if (rc == SQLITE_NOMEM)
        return AFV_E_SYNC_TOO_LARGE; /* the fixed heap: a col row or a statement over the cap */
    return AFV_E_SYNC_LOCAL;
}

static int exec(AfvCol *c, const char *sql)
{
    int rc = sqlite3_exec(c->db, sql, NULL, NULL, NULL);
    return rc == SQLITE_OK ? 0 : db_error(c, rc);
}

static int prep(AfvCol *c, const char *sql, sqlite3_stmt **st)
{
    int rc = sqlite3_prepare_v2(c->db, sql, -1, st, NULL);
    if (rc != SQLITE_OK) {
        *st = NULL;
        return db_error(c, rc);
    }
    return 0;
}

/* Steps a statement that returns no row, then finalizes it. */
static int run(AfvCol *c, sqlite3_stmt *st)
{
    int rc = sqlite3_step(st);
    int out = rc == SQLITE_DONE ? 0 : db_error(c, rc);
    sqlite3_finalize(st);
    return out;
}

/* Steps a reused statement that returns no row, then resets it. */
static int run_reset(AfvCol *c, sqlite3_stmt *st)
{
    int rc = sqlite3_step(st);
    int out = rc == SQLITE_DONE ? 0 : db_error(c, rc);
    sqlite3_reset(st);
    sqlite3_clear_bindings(st);
    return out;
}

static int exec1(AfvCol *c, const char *sql, int64_t a)
{
    sqlite3_stmt *st;
    int rc = prep(c, sql, &st);
    if (rc)
        return rc;
    sqlite3_bind_int64(st, 1, a);
    return run(c, st);
}

static const char *const json_columns[] = {"conf", "models", "decks", "dconf", "tags"};

static int is_json_column(const char *column)
{
    for (size_t i = 0; i < sizeof(json_columns) / sizeof(json_columns[0]); i++)
        if (!strcmp(column, json_columns[i]))
            return 1;
    return 0;
}

static int open_db(AfvCol *c, const char *path, int flags)
{
    int rc;
    memset(c, 0, sizeof(*c));
    if (strlen(path) >= sizeof(c->path))
        return AFV_E_SYNC_LOCAL;
    memcpy(c->path, path, strlen(path) + 1);
    rc = sqlite3_open_v2(path, &c->db, flags, NULL);
    if (rc != SQLITE_OK) {
        int out = db_error(c, rc);
        sqlite3_close(c->db);
        c->db = NULL;
        return out;
    }
    /* A rollback journal that commits by zeroing its header (no directory sync needed for the
     * commit to be durable), SQLite's pages cached up to 1 MiB of its fixed heap. */
    rc = exec(c, "PRAGMA journal_mode=PERSIST; PRAGMA journal_size_limit=1048576; PRAGMA synchronous=FULL;"
                 "PRAGMA cache_size=-1024; PRAGMA foreign_keys=OFF");
    if (rc) {
        sqlite3_close(c->db);
        c->db = NULL;
    }
    return rc;
}

/* The tables and columns of rslib's schema11.sql, in order. */
static const char *const schema_tables[][19] = {
    {"col", "id", "crt", "mod", "scm", "ver", "dty", "usn", "ls", "conf", "models", "decks", "dconf", "tags", NULL},
    {"notes", "id", "guid", "mid", "mod", "usn", "tags", "flds", "sfld", "csum", "flags", "data", NULL},
    {"cards", "id", "nid", "did", "ord", "mod", "usn", "type", "queue", "due", "ivl", "factor", "reps", "lapses",
     "left", "odue", "odid", "flags", "data"},
    {"revlog", "id", "cid", "usn", "ease", "ivl", "lastIvl", "factor", "time", "type", NULL},
    {"graves", "usn", "oid", "type", NULL},
};

static int check_schema(AfvCol *c)
{
    sqlite3_stmt *st;
    int rc, ver = -1, rows = 0;
    for (size_t t = 0; t < sizeof(schema_tables) / sizeof(schema_tables[0]); t++) {
        char sql[64];
        int i = 1;
        afv_snprintf(sql, sizeof(sql), "PRAGMA table_info(%s)", schema_tables[t][0]);
        if ((rc = prep(c, sql, &st)))
            return rc;
        while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
            const char *name = (const char *)sqlite3_column_text(st, 1);
            if (i >= 19 || !schema_tables[t][i] || !name || strcmp(name, schema_tables[t][i])) {
                sqlite3_finalize(st);
                afv_snprintf(c->err, sizeof(c->err), "table %s: not Anki's schema 11", schema_tables[t][0]);
                return AFV_E_SYNC_LOCAL;
            }
            i++;
        }
        sqlite3_finalize(st);
        if (rc != SQLITE_DONE)
            return db_error(c, rc);
        if (i == 1 || (i < 19 && schema_tables[t][i])) {
            afv_snprintf(c->err, sizeof(c->err), "table %s: missing or not Anki's schema 11", schema_tables[t][0]);
            return AFV_E_SYNC_LOCAL;
        }
    }
    if ((rc = prep(c, "SELECT ver FROM col", &st)))
        return rc;
    while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
        ver = sqlite3_column_int(st, 0);
        rows++;
    }
    sqlite3_finalize(st);
    if (rc != SQLITE_DONE)
        return db_error(c, rc);
    if (rows != 1 || ver != 11) {
        afv_snprintf(c->err, sizeof(c->err), "col: %d rows, schema %d (want 1 row, schema 11)", rows, ver);
        return AFV_E_SYNC_LOCAL;
    }
    return 0;
}

int afv_col_open(AfvCol *c, const char *path)
{
    int rc = open_db(c, path, SQLITE_OPEN_READWRITE);
    if (!rc && (rc = check_schema(c)) != 0) {
        sqlite3_close(c->db);
        c->db = NULL;
    }
    return rc;
}

static void finalize_cached(AfvCol *c)
{
    sqlite3_stmt **st[] = {&c->st_note_get, &c->st_note_put, &c->st_card_get, &c->st_card_put, &c->st_revlog_put};
    for (size_t i = 0; i < sizeof(st) / sizeof(st[0]); i++) {
        sqlite3_finalize(*st[i]);
        *st[i] = NULL;
    }
}

void afv_col_close(AfvCol *c)
{
    if (!c->db)
        return;
    if (c->in_trx)
        afv_col_rollback(c);
    finalize_cached(c);
    sqlite3_close(c->db);
    c->db = NULL;
}

int afv_col_meta(AfvCol *c, AfvColMeta *m)
{
    sqlite3_stmt *st;
    int rc;
    memset(m, 0, sizeof(*m));
    if ((rc = prep(c, "SELECT mod, scm, ls, crt, usn, NOT EXISTS (SELECT 1 FROM cards) FROM col", &st)))
        return rc;
    rc = sqlite3_step(st);
    if (rc == SQLITE_ROW) {
        m->mod = sqlite3_column_int64(st, 0);
        m->scm = sqlite3_column_int64(st, 1);
        m->ls = sqlite3_column_int64(st, 2);
        m->crt = sqlite3_column_int64(st, 3);
        m->usn = sqlite3_column_int64(st, 4);
        m->empty = sqlite3_column_int(st, 5);
        rc = 0;
    } else {
        rc = db_error(c, rc);
    }
    sqlite3_finalize(st);
    return rc;
}

int afv_col_begin(AfvCol *c)
{
    int rc = exec(c, "BEGIN IMMEDIATE");
    if (!rc)
        c->in_trx = 1;
    return rc;
}

int afv_col_commit(AfvCol *c)
{
    int rc = exec(c, "COMMIT");
    if (!rc)
        c->in_trx = 0;
    return rc;
}

void afv_col_rollback(AfvCol *c)
{
    finalize_cached(c);
    if (c->in_trx)
        sqlite3_exec(c->db, "ROLLBACK", NULL, NULL, NULL);
    c->in_trx = 0;
}

int afv_col_set_mod(AfvCol *c, int64_t mod_ms)
{
    return exec1(c, "UPDATE col SET mod = ?1", mod_ms);
}

/* ---------------- JSON columns ---------------- */

static int col_text(AfvCol *c, const char *column, sqlite3_stmt **st, const char **text, size_t *n)
{
    char sql[48];
    int rc;
    if (!is_json_column(column))
        return AFV_E_SYNC_LOCAL;
    afv_snprintf(sql, sizeof(sql), "SELECT %s FROM col", column);
    if ((rc = prep(c, sql, st)))
        return rc;
    rc = sqlite3_step(*st);
    if (rc != SQLITE_ROW) {
        rc = db_error(c, rc == SQLITE_DONE ? SQLITE_CORRUPT : rc);
        sqlite3_finalize(*st);
        *st = NULL;
        return rc;
    }
    *text = (const char *)sqlite3_column_text(*st, 0);
    *n = (size_t)sqlite3_column_bytes(*st, 0);
    if (!*text) {
        sqlite3_finalize(*st);
        *st = NULL;
        return db_error(c, SQLITE_NOMEM);
    }
    return 0;
}

/* A number token as an integer; a fraction (an old client's 2500.0) is cut toward zero. */
static int num_lenient(AfvJp *p, int64_t *v)
{
    char *dot;
    if (!afv_jp_int(p, v))
        return 0;
    dot = strchr(p->str, '.');
    if (dot && !strpbrk(p->str, "eE")) {
        char saved = *dot;
        int rc;
        *dot = '\0';
        rc = afv_jp_int(p, v);
        *dot = saved;
        return rc;
    }
    return AFV_E_PARSE;
}

static int count_items(AfvJp *p)
{
    int n = 0;
    for (;;) {
        AfvJpTok t = afv_jp_next(p);
        if (t == AFV_JP_ARR_END)
            return n;
        if (t == AFV_JP_ERROR || afv_jp_finish_value(p, t) < 0)
            return -1;
        n++;
    }
}

/* The member's value, whose first token t has just been read: its depth-1 facts. */
static int scan_value(AfvJp *p, AfvJpTok t, const char *text, AfvColMember *m)
{
    size_t start = (size_t)p->tok_start;
    if (t != AFV_JP_OBJ)
        return afv_jp_finish_value(p, t);
    m->is_object = 1;
    for (;;) {
        AfvJpTok k = afv_jp_next(p), v;
        if (k == AFV_JP_OBJ_END)
            return 0;
        if (k != AFV_JP_KEY)
            return AFV_E_PARSE;
        if (p->trunc) { /* a long name is none of these */
            if (afv_jp_skip(p) < 0)
                return AFV_E_PARSE;
            continue;
        }
        if (!strcmp(p->str, "id") || !strcmp(p->str, "mod") || !strcmp(p->str, "usn") || !strcmp(p->str, "sortf") ||
            !strcmp(p->str, "dyn")) {
            char which = p->str[0] == 'i' ? 'i' : p->str[0] == 'm' ? 'm' : p->str[0] == 'u' ? 'u' : p->str[0];
            int64_t x;
            v = afv_jp_next(p);
            if (v == AFV_JP_NUM && !num_lenient(p, &x)) {
                AfvColSpan span = {(size_t)p->tok_start - start, (size_t)(p->tok_end - p->tok_start)};
                if (which == 'i') {
                    m->id = x;
                    m->has_id = 1;
                } else if (which == 'm') {
                    m->mod = x;
                    m->has_mod = 1;
                    m->mod_at = span;
                } else if (which == 'u') {
                    m->usn = x;
                    m->has_usn = 1;
                    m->usn_at = span;
                } else if (which == 's') {
                    m->sortf = (int)x;
                } else {
                    m->dyn = (int)x;
                }
                continue;
            }
            if (v == AFV_JP_TRUE || v == AFV_JP_FALSE) { /* (dyn as a boolean, as schema 11 allows) */
                if (which == 'd')
                    m->dyn = v == AFV_JP_TRUE;
                continue;
            }
            if (afv_jp_finish_value(p, v) < 0)
                return AFV_E_PARSE;
        } else if (!strcmp(p->str, "name")) {
            v = afv_jp_next(p);
            if (v == AFV_JP_STR) {
                size_t n = p->str_len < sizeof(m->name) - 1 ? p->str_len : sizeof(m->name) - 1;
                memcpy(m->name, p->str, n);
                m->name[n] = '\0';
                m->name_trunc = p->trunc || n < p->str_len;
                m->name_at.at = (size_t)p->tok_start - start;
                m->name_at.len = (size_t)(p->tok_end - p->tok_start);
                continue;
            }
            if (afv_jp_finish_value(p, v) < 0)
                return AFV_E_PARSE;
        } else if (!strcmp(p->str, "flds") || !strcmp(p->str, "tmpls")) {
            int f = p->str[0] == 'f', n;
            v = afv_jp_next(p);
            if (v == AFV_JP_ARR) {
                if ((n = count_items(p)) < 0)
                    return AFV_E_PARSE;
                if (f)
                    m->nflds = n;
                else
                    m->ntmpls = n;
                continue;
            }
            if (afv_jp_finish_value(p, v) < 0)
                return AFV_E_PARSE;
        } else if (afv_jp_skip(p) < 0) {
            return AFV_E_PARSE;
        }
    }
    (void)text;
}

/* fn for each member of the JSON object text: 0, 1 (fn stopped), or < 0. */
static int scan_text(const char *text, size_t n, int (*fn)(void *ud, const AfvColMember *m), void *ud)
{
    AfvJp p;
    char key[KEY_MAX];
    AfvJpTok t;
    afv_jp_init_mem(&p, text, n, key, sizeof(key));
    if (afv_jp_next(&p) != AFV_JP_OBJ)
        return AFV_E_SYNC_LOCAL;
    for (;;) {
        AfvColMember m;
        char name[KEY_MAX];
        size_t vstart;
        int rc;
        t = afv_jp_next(&p);
        if (t == AFV_JP_OBJ_END)
            break;
        if (t != AFV_JP_KEY)
            return AFV_E_SYNC_LOCAL;
        memset(&m, 0, sizeof(m));
        memcpy(name, key, p.str_len + 1);
        m.key = name;
        m.key_trunc = p.trunc;
        m.raw_key = text + p.tok_start;
        m.raw_key_len = (size_t)(p.tok_end - p.tok_start);
        t = afv_jp_next(&p);
        if (t == AFV_JP_ERROR)
            return AFV_E_SYNC_LOCAL;
        vstart = (size_t)p.tok_start;
        if (t == AFV_JP_NUM)
            m.has_usn = !num_lenient(&p, &m.usn); /* (col.tags: {"tag": usn}) */
        if (scan_value(&p, t, text, &m) < 0)
            return AFV_E_SYNC_LOCAL;
        m.raw = text + vstart;
        m.raw_len = (size_t)p.offset - vstart;
        if ((rc = fn(ud, &m)) != 0)
            return rc;
    }
    return afv_jp_next(&p) == AFV_JP_EOF ? 0 : AFV_E_SYNC_LOCAL;
}

int afv_col_scan(AfvCol *c, const char *column, int (*fn)(void *ud, const AfvColMember *m), void *ud)
{
    sqlite3_stmt *st;
    const char *text;
    size_t n;
    int rc = col_text(c, column, &st, &text, &n);
    if (rc)
        return rc;
    rc = scan_text(text, n, fn, ud);
    sqlite3_finalize(st);
    if (rc == AFV_E_SYNC_LOCAL)
        afv_snprintf(c->err, sizeof(c->err), "col.%s is not a JSON object", column);
    return rc < 0 ? rc : 0;
}

/* ---- the rewrite of a column: members kept, dropped, replaced or patched, others added ---- */

enum { KEEP, DROP, REPLACE, PATCH };

typedef struct {
    int action;
    const char *repl; /* REPLACE: the new value's bytes */
    size_t repl_len;
    /* PATCH: these depth-1 values replaced (has_*), the rest of the value as it is */
    int set_usn, set_mod, set_name;
    int64_t usn, mod;
    const char *name;
    const AfvColMember *src; /* PATCH of another object's bytes (a staged one), NULL: the member's */
} Decision;

typedef struct {
    AfvSink *out;
    int n; /* members written */
} Members;

static void member_begin(Members *w, const char *key, size_t key_len, int raw_key)
{
    if (w->n++)
        afv_sink_put(w->out, ",", 1);
    if (raw_key)
        afv_sink_put(w->out, key, key_len);
    else
        afv_sink_jstr(w->out, key, key_len);
    afv_sink_put(w->out, ":", 1);
}

/* raw with the decision's spans replaced (they are in increasing order of position). */
static void write_patched(AfvSink *out, const char *raw, size_t raw_len, const AfvColMember *m, const Decision *d)
{
    struct { size_t at, len; int which; } spans[3];
    int n = 0;
    size_t at = 0;
    if (d->set_usn && m->usn_at.len)
        spans[n].at = m->usn_at.at, spans[n].len = m->usn_at.len, spans[n++].which = 'u';
    if (d->set_mod && m->mod_at.len)
        spans[n].at = m->mod_at.at, spans[n].len = m->mod_at.len, spans[n++].which = 'm';
    if (d->set_name && m->name_at.len)
        spans[n].at = m->name_at.at, spans[n].len = m->name_at.len, spans[n++].which = 'n';
    for (int i = 1; i < n; i++) /* (sort the three by position) */
        for (int j = i; j > 0 && spans[j - 1].at > spans[j].at; j--) {
            size_t ta = spans[j].at, tl = spans[j].len;
            int tw = spans[j].which;
            spans[j] = spans[j - 1];
            spans[j - 1].at = ta, spans[j - 1].len = tl, spans[j - 1].which = tw;
        }
    for (int i = 0; i < n; i++) {
        afv_sink_put(out, raw + at, spans[i].at - at);
        if (spans[i].which == 'u')
            afv_sink_i64(out, d->usn);
        else if (spans[i].which == 'm')
            afv_sink_i64(out, d->mod);
        else
            afv_sink_jstr(out, d->name, strlen(d->name));
        at = spans[i].at + spans[i].len;
    }
    afv_sink_put(out, raw + at, raw_len - at);
}

typedef struct {
    int (*decide)(void *ud, const AfvColMember *m, Decision *d);
    void (*after)(void *ud);             /* may be NULL: after the member is written */
    int (*append)(void *ud, Members *w); /* may be NULL */
    void *ud;
    Members w;
    int err;
} Rewrite;

static int rewrite_member(void *ud, const AfvColMember *m)
{
    Rewrite *r = (Rewrite *)ud;
    Decision d;
    int rc;
    memset(&d, 0, sizeof(d));
    if ((rc = r->decide(r->ud, m, &d)) < 0)
        return rc;
    if (d.action == DROP)
        return 0;
    member_begin(&r->w, m->raw_key, m->raw_key_len, 1);
    if (d.action == REPLACE)
        afv_sink_put(r->w.out, d.repl, d.repl_len);
    else if (d.action == PATCH && d.src)
        write_patched(r->w.out, d.src->raw, d.src->raw_len, d.src, &d);
    else if (d.action == PATCH)
        write_patched(r->w.out, m->raw, m->raw_len, m, &d);
    else
        afv_sink_put(r->w.out, m->raw, m->raw_len);
    if (r->after)
        r->after(r->ud);
    return r->w.out->err;
}

/* Rewrites col.<column> through decide (and append), its result built in the arena's free
 * space, then written back. The arena is as it was after. */
static int rewrite_column(AfvCol *c, AfvArena *a, const char *column, Rewrite *r)
{
    size_t mark = afv_arena_mark(a);
    sqlite3_stmt *st = NULL, *up;
    const char *text;
    size_t n;
    AfvArenaSink o;
    char sql[48];
    int rc;
    afv_arena_sink_init(&o, a, AFV_COL_ROW_MAX);
    if ((rc = col_text(c, column, &st, &text, &n)))
        return rc;
    if (n > AFV_COL_ROW_MAX) {
        sqlite3_finalize(st);
        afv_snprintf(c->err, sizeof(c->err), "col.%s is %u bytes, over the %u-byte cap", column, (unsigned)n,
                     (unsigned)AFV_COL_ROW_MAX);
        return AFV_E_SYNC_TOO_LARGE;
    }
    r->w.out = &o.sink;
    r->w.n = 0;
    afv_sink_put(&o.sink, "{", 1);
    rc = scan_text(text, n, rewrite_member, r);
    if (!rc && r->append)
        rc = r->append(r->ud, &r->w);
    afv_sink_put(&o.sink, "}", 1);
    sqlite3_finalize(st);
    if (!rc && o.sink.err)
        rc = o.sink.err;
    if (rc == AFV_E_SYNC_LOCAL)
        afv_snprintf(c->err, sizeof(c->err), "col.%s is not a JSON object", column);
    if (!rc) {
        afv_snprintf(sql, sizeof(sql), "UPDATE col SET %s = ?1", column);
        if (!(rc = prep(c, sql, &up))) {
            sqlite3_bind_text(up, 1, o.data ? (const char *)o.data : "{}", o.data ? (int)o.len : 2, SQLITE_STATIC);
            rc = run(c, up);
        }
    }
    afv_arena_release(a, mark);
    return rc;
}

/* ---- one member added or replaced ---- */

typedef struct {
    const char *key;
    const char *raw;
    size_t n;
    int done;
} PutMember;

static int put_decide(void *ud, const AfvColMember *m, Decision *d)
{
    PutMember *pm = (PutMember *)ud;
    if (!m->key_trunc && !strcmp(m->key, pm->key)) {
        d->action = REPLACE;
        d->repl = pm->raw;
        d->repl_len = pm->n;
        pm->done = 1;
    }
    return 0;
}

static int put_append(void *ud, Members *w)
{
    PutMember *pm = (PutMember *)ud;
    if (!pm->done) {
        member_begin(w, pm->key, strlen(pm->key), 0);
        afv_sink_put(w->out, pm->raw, pm->n);
    }
    return w->out->err;
}

int afv_col_put_member(AfvCol *c, AfvArena *a, const char *column, const char *key, const char *raw, size_t n)
{
    PutMember pm = {key, raw, n, 0};
    Rewrite r;
    memset(&r, 0, sizeof(r));
    r.decide = put_decide;
    r.append = put_append;
    r.ud = &pm;
    return rewrite_column(c, a, column, &r);
}

/* ---------------- graves ---------------- */

int afv_col_pending_graves(AfvCol *c, int64_t usn, int (*fn)(void *ud, int kind, int64_t id), void *ud)
{
    sqlite3_stmt *st;
    int rc = prep(c, "SELECT oid, type FROM graves WHERE usn = -1", &st);
    if (rc)
        return rc;
    while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
        int k = fn(ud, sqlite3_column_int(st, 1), sqlite3_column_int64(st, 0));
        if (k < 0) {
            sqlite3_finalize(st);
            return k;
        }
    }
    sqlite3_finalize(st);
    if (rc != SQLITE_DONE)
        return db_error(c, rc);
    return exec1(c, "UPDATE graves SET usn = ?1 WHERE usn = -1", usn);
}

int afv_col_apply_grave(AfvCol *c, int kind, int64_t id, int64_t usn)
{
    sqlite3_stmt *st;
    int rc;
    if (kind == AFV_GRAVE_NOTE)
        rc = exec1(c, "DELETE FROM notes WHERE id = ?1", id);
    else if (kind == AFV_GRAVE_CARD)
        rc = exec1(c, "DELETE FROM cards WHERE id = ?1", id);
    else if (kind == AFV_GRAVE_DECK)
        rc = 0; /* col.decks: afv_col_remove_decks */
    else
        return AFV_E_HTTP;
    if (rc || (rc = prep(c, "INSERT INTO graves (usn, oid, type) VALUES (?1, ?2, ?3)", &st)))
        return rc;
    sqlite3_bind_int64(st, 1, usn);
    sqlite3_bind_int64(st, 2, id);
    sqlite3_bind_int(st, 3, kind);
    return run(c, st);
}

typedef struct {
    const int64_t *ids;
    int n;
} Ids;

static int remove_decide(void *ud, const AfvColMember *m, Decision *d)
{
    const Ids *ids = (const Ids *)ud;
    for (int i = 0; i < ids->n; i++)
        if (m->has_id && m->id == ids->ids[i])
            d->action = DROP;
    return 0;
}

int afv_col_remove_decks(AfvCol *c, AfvArena *a, const int64_t *ids, int n)
{
    Ids x = {ids, n};
    Rewrite r;
    if (!n)
        return 0;
    memset(&r, 0, sizeof(r));
    r.decide = remove_decide;
    r.ud = &x;
    return rewrite_column(c, a, "decks", &r);
}

/* ---------------- the unchunked changes ---------------- */

static const char *kind_column(int kind)
{
    return kind == AFV_COL_NOTETYPES ? "models" : kind == AFV_COL_DECKS ? "decks" : "dconf";
}

typedef struct {
    int64_t usn;
    AfvSink *out;
    int n;
} Pending;

static int pending_decide(void *ud, const AfvColMember *m, Decision *d)
{
    Pending *pd = (Pending *)ud;
    if (m->is_object && m->has_usn && m->usn == -1) {
        d->action = PATCH;
        d->set_usn = 1;
        d->usn = pd->usn;
        /* the object as sent: its usn the server's (rslib maybe_update_object_usns) */
        if (pd->n++)
            afv_sink_put(pd->out, ",", 1);
        write_patched(pd->out, m->raw, m->raw_len, m, d);
        return pd->out->err;
    }
    return 0;
}

int afv_col_pending_objects(AfvCol *c, AfvArena *a, int kind, int64_t usn, AfvSink *out, int *n)
{
    Pending pd = {usn, out, 0};
    Rewrite r;
    int rc;
    memset(&r, 0, sizeof(r));
    r.decide = pending_decide;
    r.ud = &pd;
    rc = rewrite_column(c, a, kind_column(kind), &r);
    *n = pd.n;
    return rc;
}

typedef struct {
    int64_t usn;
    AfvSink *out;
    int n;
    char num[24];
    size_t num_len;
} PendingTags;

static int tags_decide(void *ud, const AfvColMember *m, Decision *d)
{
    PendingTags *pt = (PendingTags *)ud;
    if (m->has_usn && m->usn == -1) {
        if (pt->n++)
            afv_sink_put(pt->out, ",", 1);
        if (m->key_trunc)
            afv_sink_put(pt->out, m->raw_key, m->raw_key_len);
        else
            afv_sink_jstr(pt->out, m->key, strlen(m->key));
        d->action = REPLACE;
        d->repl = pt->num;
        d->repl_len = pt->num_len;
    }
    return pt->out->err;
}

int afv_col_pending_tags(AfvCol *c, AfvArena *a, int64_t usn, AfvSink *out, int *n)
{
    PendingTags pt;
    Rewrite r;
    int rc;
    memset(&pt, 0, sizeof(pt));
    pt.usn = usn;
    pt.out = out;
    pt.num_len = (size_t)afv_snprintf(pt.num, sizeof(pt.num), "%lld", (long long)usn);
    memset(&r, 0, sizeof(r));
    r.decide = tags_decide;
    r.ud = &pt;
    rc = rewrite_column(c, a, "tags", &r);
    *n = pt.n;
    return rc;
}

int afv_col_config(AfvCol *c, AfvSink *out, int64_t *crt)
{
    sqlite3_stmt *st;
    int rc = prep(c, "SELECT conf, crt FROM col", &st);
    if (rc)
        return rc;
    rc = sqlite3_step(st);
    if (rc == SQLITE_ROW) {
        const char *conf = (const char *)sqlite3_column_text(st, 0);
        int n = sqlite3_column_bytes(st, 0);
        *crt = sqlite3_column_int64(st, 1);
        rc = conf ? afv_sink_put(out, conf, (size_t)n) : db_error(c, SQLITE_NOMEM);
    } else {
        rc = db_error(c, rc);
    }
    sqlite3_finalize(st);
    return rc;
}

/* ---- staging the server's objects ---- */

int afv_col_stage_begin(AfvCol *c)
{
    afv_col_stage_end(c);
    return exec(c, "CREATE TABLE afv_stage (kind INTEGER NOT NULL, id INTEGER NOT NULL, mod INTEGER NOT NULL,"
                   " nflds INTEGER NOT NULL, ntmpls INTEGER NOT NULL, name TEXT NOT NULL, json TEXT NOT NULL,"
                   " usn_at INTEGER, usn_len INTEGER, mod_at INTEGER, mod_len INTEGER, name_at INTEGER,"
                   " name_len INTEGER, seen INTEGER NOT NULL DEFAULT 0, PRIMARY KEY (kind, id));"
                   "CREATE TABLE afv_stage_tags (tag TEXT NOT NULL PRIMARY KEY)");
}

void afv_col_stage_end(AfvCol *c)
{
    sqlite3_exec(c->db, "DROP TABLE IF EXISTS afv_stage; DROP TABLE IF EXISTS afv_stage_tags", NULL, NULL, NULL);
}

/* One object's depth-1 facts (its spans relative to its first byte). */
static int scan_object(const char *json, size_t n, AfvColMember *m)
{
    AfvJp p;
    char str[KEY_MAX];
    AfvJpTok t;
    memset(m, 0, sizeof(*m));
    afv_jp_init_mem(&p, json, n, str, sizeof(str));
    t = afv_jp_next(&p);
    if (t != AFV_JP_OBJ || scan_value(&p, t, json, m) < 0 || afv_jp_next(&p) != AFV_JP_EOF)
        return AFV_E_HTTP;
    m->raw = json;
    m->raw_len = n;
    return 0;
}

int afv_col_stage_object(AfvCol *c, AfvArena *a, int kind, const char *json, size_t n)
{
    sqlite3_stmt *st;
    AfvColMember m;
    int rc;
    (void)a;
    if (scan_object(json, n, &m) || !m.has_id || !m.has_mod || m.name_trunc)
        return AFV_E_HTTP; /* not an object with an id, a mod and a name of its own */
    rc = prep(c, "INSERT OR REPLACE INTO afv_stage (kind, id, mod, nflds, ntmpls, name, json, usn_at, usn_len, mod_at,"
                 " mod_len, name_at, name_len) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13)",
              &st);
    if (rc)
        return rc;
    sqlite3_bind_int(st, 1, kind);
    sqlite3_bind_int64(st, 2, m.id);
    sqlite3_bind_int64(st, 3, m.mod);
    sqlite3_bind_int(st, 4, m.nflds);
    sqlite3_bind_int(st, 5, m.ntmpls);
    sqlite3_bind_text(st, 6, m.name, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 7, json, (int)n, SQLITE_STATIC);
    sqlite3_bind_int64(st, 8, (int64_t)m.usn_at.at);
    sqlite3_bind_int64(st, 9, (int64_t)m.usn_at.len);
    sqlite3_bind_int64(st, 10, (int64_t)m.mod_at.at);
    sqlite3_bind_int64(st, 11, (int64_t)m.mod_at.len);
    sqlite3_bind_int64(st, 12, (int64_t)m.name_at.at);
    sqlite3_bind_int64(st, 13, (int64_t)m.name_at.len);
    return run(c, st);
}

#define STAGE_CONF 9

int afv_col_stage_conf(AfvCol *c, const char *json, size_t n)
{
    sqlite3_stmt *st;
    int rc = prep(c, "INSERT OR REPLACE INTO afv_stage (kind, id, mod, nflds, ntmpls, name, json)"
                     " VALUES (9, 0, 0, 0, 0, '', ?1)",
                  &st);
    if (rc)
        return rc;
    sqlite3_bind_text(st, 1, json, (int)n, SQLITE_STATIC);
    return run(c, st);
}

int afv_col_stage_tag(AfvCol *c, const char *tag)
{
    sqlite3_stmt *st;
    int rc = prep(c, "INSERT OR IGNORE INTO afv_stage_tags (tag) VALUES (?1)", &st);
    if (rc)
        return rc;
    sqlite3_bind_text(st, 1, tag, -1, SQLITE_TRANSIENT);
    return run(c, st);
}

/* A name's hash, ASCII letters folded: names compare as rslib's unicase does for ASCII (other
 * scripts' case folding is not applied: a near-identical name in, say, Cyrillic case is kept). */
static uint64_t name_hash(const char *s)
{
    uint64_t h = 1469598103934665603ull;
    for (; *s; s++) {
        unsigned char ch = (unsigned char)*s;
        if (ch >= 'A' && ch <= 'Z')
            ch = (unsigned char)(ch + 32);
        h = (h ^ ch) * 1099511628211ull;
    }
    return h;
}

typedef struct {
    int64_t id;
    uint64_t hash;
} Named;

typedef struct {
    AfvCol *c;
    int kind;
    int64_t usn, now;
    Named *names;      /* every object's id and name hash, for the names' uniqueness */
    int n_names, cap;
    int64_t *seen;     /* the staged ids merged into an existing member */
    int n_seen;
    sqlite3_stmt *get;
    AfvColMember staged; /* the staged object of the current decision (its bytes are get's) */
    char new_name[300];
} Merge;

static int collect_names(void *ud, const AfvColMember *m)
{
    Merge *g = (Merge *)ud;
    if (!m->is_object)
        return 0;
    if (g->n_names >= g->cap)
        return AFV_E_SYNC_TOO_LARGE;
    g->names[g->n_names].id = m->has_id ? m->id : 0;
    g->names[g->n_names].hash = name_hash(m->name);
    g->n_names++;
    return 0;
}

/* The staged object's name made unique among the others' (rslib ensure_*_name_unique: "+"
 * appended until no other object has it). 1: renamed (into g->new_name). */
static int unique_name(Merge *g, int64_t id, const char *name)
{
    size_t len = strlen(name);
    int renamed = 0;
    if (len >= sizeof(g->new_name) - 32)
        return 0;
    memcpy(g->new_name, name, len + 1);
    for (int tries = 0; tries < 16; tries++) {
        uint64_t h = name_hash(g->new_name);
        int clash = 0;
        for (int i = 0; i < g->n_names && !clash; i++)
            clash = g->names[i].hash == h && g->names[i].id != id;
        if (!clash)
            break;
        g->new_name[len++] = '+';
        g->new_name[len] = '\0';
        renamed = 1;
    }
    for (int i = 0; i < g->n_names; i++) /* the object's entry: its name now this one */
        if (g->names[i].id == id)
            g->names[i].hash = name_hash(g->new_name);
    return renamed;
}

/* A staged row's bytes and patch spans as a member's (columns from base: json, usn_at, usn_len,
 * mod_at, mod_len, name_at, name_len). */
static void staged_member(sqlite3_stmt *st, AfvColMember *m, int base)
{
    memset(m, 0, sizeof(*m));
    m->raw = (const char *)sqlite3_column_text(st, base);
    m->raw_len = (size_t)sqlite3_column_bytes(st, base);
    m->usn_at.at = (size_t)sqlite3_column_int64(st, base + 1);
    m->usn_at.len = (size_t)sqlite3_column_int64(st, base + 2);
    m->mod_at.at = (size_t)sqlite3_column_int64(st, base + 3);
    m->mod_at.len = (size_t)sqlite3_column_int64(st, base + 4);
    m->name_at.at = (size_t)sqlite3_column_int64(st, base + 5);
    m->name_at.len = (size_t)sqlite3_column_int64(st, base + 6);
}

/* The staged object replaces the member as rslib's merge_notetypes / merge_decks /
 * merge_deck_config decide: when the member's mod is not newer (a note type whose field or
 * template count differs: ResyncRequired). */
static int merge_decide(void *ud, const AfvColMember *m, Decision *d)
{
    Merge *g = (Merge *)ud;
    int rc;
    sqlite3_reset(g->get); /* (the previous decision's bytes are written by now) */
    if (!m->is_object || !m->has_id)
        return 0;
    sqlite3_bind_int(g->get, 1, g->kind);
    sqlite3_bind_int64(g->get, 2, m->id);
    rc = sqlite3_step(g->get);
    if (rc == SQLITE_DONE)
        return 0;
    if (rc != SQLITE_ROW)
        return db_error(g->c, rc);
    {
        int64_t mod = sqlite3_column_int64(g->get, 0);
        int nflds = sqlite3_column_int(g->get, 1), ntmpls = sqlite3_column_int(g->get, 2);
        const char *name = (const char *)sqlite3_column_text(g->get, 3);
        int proceed = m->has_mod ? m->mod <= mod : 1;
        if (g->n_seen >= g->cap)
            return AFV_E_SYNC_TOO_LARGE;
        g->seen[g->n_seen++] = m->id;
        if (!proceed)
            return 0;
        if (g->kind == AFV_COL_NOTETYPES && (nflds != m->nflds || ntmpls != m->ntmpls)) {
            afv_snprintf(g->c->err, sizeof(g->c->err), "note type %lld: its fields or templates changed",
                         (long long)m->id);
            return AFV_E_SYNC_STATE; /* rslib: "notetype schema changed" (ResyncRequired) */
        }
        staged_member(g->get, &g->staged, 4);
        if (!g->staged.raw)
            return db_error(g->c, SQLITE_NOMEM);
        if (g->kind != AFV_COL_DCONF && name && unique_name(g, m->id, name)) {
            d->action = PATCH;
            d->src = &g->staged;
            d->set_name = d->set_usn = d->set_mod = 1;
            d->name = g->new_name;
            d->usn = g->usn;
            d->mod = g->now;
        } else {
            d->action = REPLACE;
            d->repl = g->staged.raw;
            d->repl_len = g->staged.raw_len;
        }
    }
    return 0;
}

static int cmp_i64(const void *x, const void *y)
{
    int64_t a = *(const int64_t *)x, b = *(const int64_t *)y;
    return a < b ? -1 : a > b;
}

static int was_seen(const Merge *g, int64_t id)
{
    int lo = 0, hi = g->n_seen - 1;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        if (g->seen[mid] == id)
            return 1;
        if (g->seen[mid] < id)
            lo = mid + 1;
        else
            hi = mid - 1;
    }
    return 0;
}

/* The staged objects no member had: added. */
static int merge_append(void *ud, Members *w)
{
    Merge *g = (Merge *)ud;
    sqlite3_stmt *st;
    int rc;
    sqlite3_reset(g->get);
    qsort(g->seen, (size_t)g->n_seen, sizeof(g->seen[0]), cmp_i64);
    if ((rc = prep(g->c,
                   "SELECT id, name, json, usn_at, usn_len, mod_at, mod_len, name_at, name_len FROM afv_stage"
                   " WHERE kind = ?1 ORDER BY id",
                   &st)))
        return rc;
    sqlite3_bind_int(st, 1, g->kind);
    while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
        int64_t id = sqlite3_column_int64(st, 0);
        const char *name = (const char *)sqlite3_column_text(st, 1);
        char key[24];
        AfvColMember m;
        int k;
        if (was_seen(g, id))
            continue;
        k = afv_snprintf(key, sizeof(key), "%lld", (long long)id);
        staged_member(st, &m, 2);
        if (!m.raw) {
            rc = SQLITE_NOMEM;
            break;
        }
        if (g->kind != AFV_COL_DCONF && g->n_names < g->cap) {
            g->names[g->n_names].id = id;
            g->names[g->n_names].hash = name ? name_hash(name) : 0;
            g->n_names++;
        }
        member_begin(w, key, (size_t)k, 0);
        if (g->kind != AFV_COL_DCONF && name && unique_name(g, id, name)) {
            Decision d;
            memset(&d, 0, sizeof(d));
            d.set_name = d.set_usn = d.set_mod = 1;
            d.name = g->new_name;
            d.usn = g->usn;
            d.mod = g->now;
            write_patched(w->out, m.raw, m.raw_len, &m, &d);
        } else {
            afv_sink_put(w->out, m.raw, m.raw_len);
        }
        if (w->out->err) {
            sqlite3_finalize(st);
            return w->out->err;
        }
    }
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? 0 : db_error(g->c, rc);
}

static int staged_any(AfvCol *c, const char *sql, int kind, int *any)
{
    sqlite3_stmt *st;
    int rc = prep(c, sql, &st);
    if (rc)
        return rc;
    if (kind)
        sqlite3_bind_int(st, 1, kind);
    rc = sqlite3_step(st);
    *any = rc == SQLITE_ROW && sqlite3_column_int(st, 0);
    sqlite3_finalize(st);
    return rc == SQLITE_ROW ? 0 : db_error(c, rc);
}

static int merge_kind(AfvCol *c, AfvArena *a, int kind, int64_t usn, int64_t now)
{
    size_t mark = afv_arena_mark(a);
    Merge g;
    Rewrite r;
    int rc, any;
    if ((rc = staged_any(c, "SELECT EXISTS (SELECT 1 FROM afv_stage WHERE kind = ?1)", kind, &any)) || !any)
        return rc;
    memset(&g, 0, sizeof(g));
    g.c = c;
    g.kind = kind;
    g.usn = usn;
    g.now = now;
    g.cap = OBJECTS_MAX;
    g.seen = (int64_t *)afv_arena_alloc(a, sizeof(int64_t) * (size_t)g.cap);
    if (kind != AFV_COL_DCONF)
        g.names = (Named *)afv_arena_alloc(a, sizeof(Named) * (size_t)g.cap);
    if (!g.seen || (kind != AFV_COL_DCONF && !g.names)) {
        afv_arena_release(a, mark);
        return AFV_E_OOM;
    }
    if (kind != AFV_COL_DCONF && (rc = afv_col_scan(c, kind_column(kind), collect_names, &g))) {
        afv_arena_release(a, mark);
        return rc;
    }
    if ((rc = prep(c, "SELECT mod, nflds, ntmpls, name, json, usn_at, usn_len, mod_at, mod_len, name_at, name_len"
                      " FROM afv_stage WHERE kind = ?1 AND id = ?2",
                   &g.get))) {
        afv_arena_release(a, mark);
        return rc;
    }
    memset(&r, 0, sizeof(r));
    r.decide = merge_decide;
    r.append = merge_append;
    r.ud = &g;
    rc = rewrite_column(c, a, kind_column(kind), &r);
    sqlite3_finalize(g.get);
    afv_arena_release(a, mark);
    return rc;
}

/* ---- tags: the staged ones not there (ASCII case folded) added with the server's usn ---- */

typedef struct {
    uint64_t want;
    int seen;
} TagFind;

static int tag_find(void *ud, const AfvColMember *m)
{
    TagFind *f = (TagFind *)ud;
    if (!m->key_trunc && name_hash(m->key) == f->want) {
        f->seen = 1;
        return 1;
    }
    return 0;
}

static int keep_all(void *ud, const AfvColMember *m, Decision *d)
{
    (void)ud, (void)m, (void)d;
    return 0;
}

typedef struct {
    AfvCol *c;
    int64_t usn;
} TagMerge;

static int tags_append(void *ud, Members *w)
{
    TagMerge *t = (TagMerge *)ud;
    sqlite3_stmt *st, *cur;
    const char *text;
    size_t n;
    int rc = prep(t->c, "SELECT tag FROM afv_stage_tags ORDER BY tag", &st);
    if (rc)
        return rc;
    if ((rc = col_text(t->c, "tags", &cur, &text, &n))) {
        sqlite3_finalize(st);
        return rc;
    }
    while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
        const char *tag = (const char *)sqlite3_column_text(st, 0);
        TagFind f;
        if (!tag)
            continue;
        f.want = name_hash(tag);
        f.seen = 0;
        if (scan_text(text, n, tag_find, &f) < 0) {
            sqlite3_finalize(cur);
            sqlite3_finalize(st);
            return AFV_E_SYNC_LOCAL;
        }
        if (!f.seen) {
            member_begin(w, tag, strlen(tag), 0);
            afv_sink_i64(w->out, t->usn);
        }
    }
    sqlite3_finalize(cur);
    sqlite3_finalize(st);
    if (rc != SQLITE_DONE)
        return db_error(t->c, rc);
    return w->out->err;
}

int afv_col_merge_staged(AfvCol *c, AfvArena *a, int64_t usn, int64_t now, int64_t crt)
{
    int rc = 0, any = 0;
    for (int kind = AFV_COL_NOTETYPES; !rc && kind <= AFV_COL_DCONF; kind++)
        rc = merge_kind(c, a, kind, usn, now);
    if (!rc)
        rc = staged_any(c, "SELECT EXISTS (SELECT 1 FROM afv_stage_tags)", 0, &any);
    if (!rc && any) {
        TagMerge t = {c, usn};
        Rewrite r;
        memset(&r, 0, sizeof(r));
        r.decide = keep_all;
        r.append = tags_append;
        r.ud = &t;
        rc = rewrite_column(c, a, "tags", &r);
    }
    if (!rc && crt)
        rc = exec1(c, "UPDATE col SET crt = ?1", crt);
    /* rslib set_all_config: the server's configuration, when it sent one, replaces the local one */
    if (!rc)
        rc = exec(c, "UPDATE col SET conf = (SELECT json FROM afv_stage WHERE kind = 9)"
                     " WHERE EXISTS (SELECT 1 FROM afv_stage WHERE kind = 9)");
    return rc;
}

/* ---------------- the chunks ---------------- */

static int nt_collect(void *ud, const AfvColMember *m)
{
    AfvCol *c = (AfvCol *)ud;
    AfvColNotetype *nt;
    if (!m->is_object || !m->has_id)
        return 0;
    if (c->n_nts >= AFV_COL_NOTETYPES_MAX)
        return AFV_E_SYNC_TOO_LARGE;
    nt = &c->nts[c->n_nts++];
    nt->id = m->id;
    nt->mod = m->mod;
    nt->usn = m->usn;
    nt->nflds = m->nflds;
    nt->ntmpls = m->ntmpls;
    nt->sortf = m->sortf;
    return 0;
}

static int nt_cmp(const void *x, const void *y)
{
    const AfvColNotetype *a = (const AfvColNotetype *)x, *b = (const AfvColNotetype *)y;
    return a->id < b->id ? -1 : a->id > b->id;
}

int afv_col_load_notetypes(AfvCol *c, AfvArena *a)
{
    int rc;
    c->n_nts = 0;
    if (!(c->nts = (AfvColNotetype *)afv_arena_alloc(a, sizeof(AfvColNotetype) * AFV_COL_NOTETYPES_MAX)))
        return AFV_E_OOM;
    if ((rc = afv_col_scan(c, "models", nt_collect, c)))
        return rc;
    qsort(c->nts, (size_t)c->n_nts, sizeof(c->nts[0]), nt_cmp);
    return 0;
}

static const AfvColNotetype *find_nt(const AfvCol *c, int64_t id)
{
    int lo = 0, hi = c->n_nts - 1;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        if (c->nts[mid].id == id)
            return &c->nts[mid];
        if (c->nts[mid].id < id)
            lo = mid + 1;
        else
            hi = mid - 1;
    }
    return NULL;
}

static int cached(AfvCol *c, sqlite3_stmt **st, const char *sql)
{
    return *st ? 0 : prep(c, sql, st);
}

int afv_col_put_revlog(AfvCol *c, const int64_t v[9])
{
    int rc = cached(c, &c->st_revlog_put,
                    "INSERT OR IGNORE INTO revlog (id, cid, usn, ease, ivl, lastIvl, factor, time, type)"
                    " VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9)");
    if (rc)
        return rc;
    for (int i = 0; i < 9; i++)
        sqlite3_bind_int64(c->st_revlog_put, i + 1, v[i]);
    return run_reset(c, c->st_revlog_put);
}

/* rslib add_or_update_*_if_newer: no local row, or one not pending (usn != -1), or older. */
static int newer_than_local(AfvCol *c, sqlite3_stmt *get, int64_t id, int64_t mod, int *proceed)
{
    int rc;
    sqlite3_bind_int64(get, 1, id);
    rc = sqlite3_step(get);
    if (rc == SQLITE_ROW) {
        int64_t usn = sqlite3_column_int64(get, 0), lmod = sqlite3_column_int64(get, 1);
        *proceed = usn != -1 || lmod < mod;
        rc = 0;
    } else if (rc == SQLITE_DONE) {
        *proceed = 1;
        rc = 0;
    } else {
        rc = db_error(c, rc);
    }
    sqlite3_reset(get);
    return rc;
}

int afv_col_put_card(AfvCol *c, const int64_t v[17], const char *data)
{
    int proceed, rc = cached(c, &c->st_card_get, "SELECT usn, mod FROM cards WHERE id = ?1");
    if (!rc)
        rc = cached(c, &c->st_card_put,
                    "INSERT OR REPLACE INTO cards (id, nid, did, ord, mod, usn, type, queue, due, ivl, factor, reps,"
                    " lapses, left, odue, odid, flags, data) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11,"
                    " ?12, ?13, ?14, ?15, ?16, ?17, ?18)");
    if (rc || (rc = newer_than_local(c, c->st_card_get, v[0], v[4], &proceed)) || !proceed)
        return rc;
    for (int i = 0; i < 17; i++)
        sqlite3_bind_int64(c->st_card_put, i + 1, v[i]);
    sqlite3_bind_text(c->st_card_put, 18, data, -1, SQLITE_STATIC);
    return run_reset(c, c->st_card_put);
}

/* " a b ": rslib's join_tags of split_tags (spaces, and the ideographic space, separate). */
static size_t normalize_tags(const char *in, char *out, size_t cap)
{
    size_t n = 0;
    int pending = 0;
    if (cap < 3)
        return 0;
    for (const char *p = in; *p; p++) {
        int sep = *p == ' ' || *p == '\t' || *p == '\n' || *p == '\r';
        if (!sep && (unsigned char)p[0] == 0xE3 && (unsigned char)p[1] == 0x80 && (unsigned char)p[2] == 0x80) {
            sep = 1; /* U+3000 */
            p += 2;
        }
        if (sep) {
            pending = n > 0;
            continue;
        }
        if (n + 3 >= cap)
            break;
        if (!n || pending)
            out[n++] = ' ';
        pending = 0;
        out[n++] = *p;
    }
    if (n)
        out[n++] = ' ';
    out[n] = '\0';
    return n;
}

int afv_col_put_note(AfvCol *c, AfvArena *a, int64_t id, const char *guid, int64_t mid, int64_t mod, int64_t usn,
                     const char *tags, const char *flds, size_t flds_len, int64_t flags, const char *data)
{
    size_t mark = afv_arena_mark(a), n = 0, sort_len = 0, first_len = 0, tags_len;
    const AfvColNotetype *nt;
    const char *sort_start = NULL, *first_start = flds;
    char *clean, *sfld, *first, *tags_n;
    int proceed, fields = 1, rc;
    (void)flags, (void)data; /* rslib's add_or_update stores 0 and "" (notes/add_or_update.sql) */
    rc = cached(c, &c->st_note_get, "SELECT usn, mod FROM notes WHERE id = ?1");
    if (!rc)
        rc = cached(c, &c->st_note_put,
                    "INSERT OR REPLACE INTO notes (id, guid, mid, mod, usn, tags, flds, sfld, csum, flags, data)"
                    " VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, 0, '')");
    if (rc || (rc = newer_than_local(c, c->st_note_get, id, mod, &proceed)) || !proceed)
        return rc;
    if (!(nt = find_nt(c, mid))) {
        afv_snprintf(c->err, sizeof(c->err), "note %lld: note type %lld missing", (long long)id, (long long)mid);
        return AFV_E_SYNC_STATE; /* rslib: "note missing notetype" */
    }
    /* normalize_field: ASCII controls but \n, \t (and the separator) removed */
    if (!(clean = (char *)afv_arena_alloc(a, flds_len + 1)))
        return AFV_E_SYNC_TOO_LARGE;
    for (size_t i = 0; i < flds_len; i++) {
        unsigned char ch = (unsigned char)flds[i];
        if (ch == 0x1F)
            fields++;
        else if ((ch < 0x20 && ch != '\n' && ch != '\t') || ch == 0x7F)
            continue;
        clean[n++] = (char)ch;
    }
    clean[n] = '\0';
    if (fields != (nt->nflds > 1 ? nt->nflds : 1)) {
        afv_arena_release(a, mark);
        afv_snprintf(c->err, sizeof(c->err), "note %lld has %d fields, its note type %d", (long long)id, fields,
                     nt->nflds);
        return AFV_E_SYNC_STATE;
    }
    /* the first field and the sort field */
    {
        int f = 0;
        const char *start = clean;
        for (size_t i = 0; i <= n; i++) {
            if (i == n || clean[i] == 0x1F) {
                if (f == 0) {
                    first_start = start;
                    first_len = (size_t)(clean + i - start);
                }
                if (f == nt->sortf) {
                    sort_start = start;
                    sort_len = (size_t)(clean + i - start);
                }
                f++;
                start = clean + i + 1;
            }
        }
    }
    first = (char *)afv_arena_alloc(a, first_len + 1);
    sfld = (char *)afv_arena_alloc(a, sort_len + 1);
    tags_n = (char *)afv_arena_alloc(a, strlen(tags) + 2);
    if (!first || !sfld || !tags_n) {
        afv_arena_release(a, mark);
        return AFV_E_SYNC_TOO_LARGE;
    }
    first_len = afv_col_strip_html(first_start, first_len, first, first_len + 1);
    if (sort_start)
        sort_len = afv_col_strip_html(sort_start, sort_len, sfld, sort_len + 1);
    else
        sfld[sort_len = 0] = '\0';
    tags_len = normalize_tags(tags, tags_n, strlen(tags) + 2);
    sqlite3_bind_int64(c->st_note_put, 1, id);
    sqlite3_bind_text(c->st_note_put, 2, guid, -1, SQLITE_STATIC);
    sqlite3_bind_int64(c->st_note_put, 3, mid);
    sqlite3_bind_int64(c->st_note_put, 4, mod);
    sqlite3_bind_int64(c->st_note_put, 5, usn);
    sqlite3_bind_text(c->st_note_put, 6, tags_n, (int)tags_len, SQLITE_STATIC);
    sqlite3_bind_text(c->st_note_put, 7, clean, (int)n, SQLITE_STATIC);
    sqlite3_bind_text(c->st_note_put, 8, sfld, (int)sort_len, SQLITE_STATIC);
    sqlite3_bind_int64(c->st_note_put, 9, (int64_t)afv_col_field_checksum(first, first_len));
    rc = run_reset(c, c->st_note_put);
    afv_arena_release(a, mark);
    return rc;
}

int afv_col_pending_chunk(AfvCol *c, const char *table, int64_t usn, int max, AfvSink *out, int *n)
{
    static const char *const sql[3] = {
        "SELECT id, cid, usn, ease, ivl, lastIvl, factor, time, type FROM revlog WHERE usn = -1 LIMIT ?1",
        "SELECT id, nid, did, ord, mod, usn, type, queue, due, ivl, factor, reps, lapses, left, odue, odid, flags,"
        " data FROM cards WHERE usn = -1 LIMIT ?1",
        "SELECT id, guid, mid, mod, usn, tags, flds FROM notes WHERE usn = -1 LIMIT ?1",
    };
    int which = !strcmp(table, "revlog") ? 0 : !strcmp(table, "cards") ? 1 : !strcmp(table, "notes") ? 2 : -1;
    int64_t ids[250];
    sqlite3_stmt *st, *up;
    char upsql[64];
    int rc, k = 0;
    *n = 0;
    if (which < 0 || max > 250)
        return AFV_E_SYNC_LOCAL;
    if (max <= 0)
        return 0;
    if ((rc = prep(c, sql[which], &st)))
        return rc;
    sqlite3_bind_int(st, 1, max);
    while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
        if (k)
            afv_sink_put(out, ",", 1);
        ids[k++] = sqlite3_column_int64(st, 0);
        afv_sink_put(out, "[", 1);
        if (which == 0) { /* RevlogEntry, as a tuple */
            for (int i = 0; i < 9; i++) {
                if (i)
                    afv_sink_put(out, ",", 1);
                afv_sink_i64(out, i == 2 ? usn : sqlite3_column_int64(st, i));
            }
        } else if (which == 1) { /* CardEntry */
            for (int i = 0; i < 17; i++) {
                if (i)
                    afv_sink_put(out, ",", 1);
                afv_sink_i64(out, i == 5 ? usn : sqlite3_column_int64(st, i));
            }
            afv_sink_put(out, ",", 1);
            afv_sink_jstr(out, (const char *)sqlite3_column_text(st, 17), (size_t)sqlite3_column_bytes(st, 17));
        } else { /* NoteEntry: sfld and csum empty, flags 0, data "" (rslib From<Note>) */
            afv_sink_i64(out, sqlite3_column_int64(st, 0));
            afv_sink_put(out, ",", 1);
            afv_sink_jstr(out, (const char *)sqlite3_column_text(st, 1), (size_t)sqlite3_column_bytes(st, 1));
            afv_sink_put(out, ",", 1);
            afv_sink_i64(out, sqlite3_column_int64(st, 2));
            afv_sink_put(out, ",", 1);
            afv_sink_i64(out, sqlite3_column_int64(st, 3));
            afv_sink_put(out, ",", 1);
            afv_sink_i64(out, usn);
            afv_sink_put(out, ",", 1);
            afv_sink_jstr(out, (const char *)sqlite3_column_text(st, 5), (size_t)sqlite3_column_bytes(st, 5));
            afv_sink_put(out, ",", 1);
            afv_sink_jstr(out, (const char *)sqlite3_column_text(st, 6), (size_t)sqlite3_column_bytes(st, 6));
            afv_sink_puts(out, ",\"\",\"\",0,\"\"");
        }
        afv_sink_put(out, "]", 1);
        if (out->err)
            break;
    }
    sqlite3_finalize(st);
    if (out->err)
        return out->err;
    if (rc != SQLITE_DONE)
        return db_error(c, rc);
    /* (after the read: the rows leave the usn index the query walks) */
    afv_snprintf(upsql, sizeof(upsql), "UPDATE %s SET usn = ?1 WHERE id = ?2", table);
    if ((rc = prep(c, upsql, &up)))
        return rc;
    for (int i = 0; i < k && !rc; i++) {
        sqlite3_bind_int64(up, 1, usn);
        sqlite3_bind_int64(up, 2, ids[i]);
        rc = run_reset(c, up);
    }
    sqlite3_finalize(up);
    *n = k;
    return rc;
}

/* ---------------- the end of a sync ---------------- */

static int count_rows(AfvCol *c, const char *sql, int64_t *n)
{
    sqlite3_stmt *st;
    int rc = prep(c, sql, &st);
    if (rc)
        return rc;
    rc = sqlite3_step(st);
    if (rc == SQLITE_ROW) {
        *n = sqlite3_column_int64(st, 0);
        rc = 0;
    } else {
        rc = db_error(c, rc);
    }
    sqlite3_finalize(st);
    return rc;
}

typedef struct {
    int64_t n;
    int pending;
} Count;

static int count_member(void *ud, const AfvColMember *m)
{
    Count *k = (Count *)ud;
    k->n++;
    if (m->has_usn && m->usn == -1)
        k->pending = 1;
    return 0;
}

int afv_col_counts(AfvCol *c, AfvArena *a, AfvColCounts *k)
{
    static const char *const pending[] = {
        "SELECT EXISTS (SELECT 1 FROM cards WHERE usn = -1)",  "SELECT EXISTS (SELECT 1 FROM notes WHERE usn = -1)",
        "SELECT EXISTS (SELECT 1 FROM revlog WHERE usn = -1)", "SELECT EXISTS (SELECT 1 FROM graves WHERE usn = -1)",
    };
    const char *columns[4] = {"models", "decks", "dconf", "tags"};
    int64_t *targets[4];
    int rc = 0;
    (void)a;
    memset(k, 0, sizeof(*k));
    targets[0] = &k->notetypes;
    targets[1] = &k->decks;
    targets[2] = &k->deck_config;
    targets[3] = NULL;
    /* rslib sanity_check_info: nothing may be left pending */
    for (size_t i = 0; i < 4 && !rc; i++) {
        int64_t any = 0;
        if (!(rc = count_rows(c, pending[i], &any)) && any) {
            afv_snprintf(c->err, sizeof(c->err), "a table had usn -1 at the sanity check");
            rc = AFV_E_SYNC_STATE;
        }
    }
    if (!rc)
        rc = count_rows(c, "SELECT count() FROM cards", &k->cards);
    if (!rc)
        rc = count_rows(c, "SELECT count() FROM notes", &k->notes);
    if (!rc)
        rc = count_rows(c, "SELECT count() FROM revlog", &k->revlog);
    if (!rc)
        rc = count_rows(c, "SELECT count() FROM graves", &k->graves);
    for (int i = 0; i < 4 && !rc; i++) {
        Count n = {0, 0};
        if (!(rc = afv_col_scan(c, columns[i], count_member, &n))) {
            if (targets[i])
                *targets[i] = n.n;
            if (n.pending) {
                afv_snprintf(c->err, sizeof(c->err), "col.%s had usn -1 at the sanity check", columns[i]);
                rc = AFV_E_SYNC_STATE;
            }
        }
    }
    return rc;
}

int afv_col_finish(AfvCol *c, int64_t server_mtime, int64_t server_usn)
{
    sqlite3_stmt *st;
    int rc = prep(c, "UPDATE col SET ls = ?1, mod = ?1, usn = ?2", &st);
    if (rc)
        return rc;
    sqlite3_bind_int64(st, 1, server_mtime);
    sqlite3_bind_int64(st, 2, server_usn + 1);
    return run(c, st);
}

int afv_col_set_schema_modified(AfvCol *c, int64_t now_ms)
{
    return exec1(c, "UPDATE col SET scm = ?1", now_ms);
}

/* before_upload's JSON columns: every object's usn, and every tag's, 0 (rslib clear_*_usns). */
static int zero_usn_decide(void *ud, const AfvColMember *m, Decision *d)
{
    (void)ud;
    if (m->has_usn && m->usn != 0) {
        if (m->is_object) {
            d->action = PATCH;
            d->set_usn = 1;
            d->usn = 0;
        } else {
            d->action = REPLACE;
            d->repl = "0";
            d->repl_len = 1;
        }
    }
    return 0;
}

int afv_col_before_upload(AfvCol *c, AfvArena *a, int64_t now_ms)
{
    static const char *const columns[] = {"models", "decks", "dconf", "tags"};
    int rc = afv_col_begin(c);
    if (rc)
        return rc;
    rc = exec(c, "DELETE FROM graves; UPDATE notes SET usn = 0 WHERE usn = -1; UPDATE cards SET usn = 0 WHERE usn = -1;"
                 "UPDATE revlog SET usn = 0 WHERE usn = -1; UPDATE col SET usn = usn + 1");
    for (size_t i = 0; i < 4 && !rc; i++) {
        Rewrite r;
        memset(&r, 0, sizeof(r));
        r.decide = zero_usn_decide;
        rc = rewrite_column(c, a, columns[i], &r);
    }
    if (!rc) {
        sqlite3_stmt *st;
        if (!(rc = prep(c, "UPDATE col SET scm = ?1, ls = ?1", &st))) {
            sqlite3_bind_int64(st, 1, now_ms);
            rc = run(c, st);
        }
    }
    if (!rc)
        rc = afv_col_commit(c);
    if (rc)
        afv_col_rollback(c);
    return rc;
}

/* ---------------- a downloaded collection's check ---------------- */

static int no_op(void *ud, const AfvColMember *m)
{
    (void)ud, (void)m;
    return 0;
}

int afv_col_verify_file(const char *path, AfvArena *a, char *why, size_t cap)
{
    AfvCol c;
    sqlite3_stmt *st;
    int rc;
    (void)a;
    why[0] = '\0';
    if ((rc = open_db(&c, path, SQLITE_OPEN_READWRITE)) != 0) {
        afv_snprintf(why, cap, "%s", c.err);
        return rc;
    }
    /* (a file not in place yet: its one update needs no journal, and leaves none behind) */
    rc = exec(&c, "PRAGMA journal_mode=OFF");
    if (!rc)
        rc = prep(&c, "PRAGMA integrity_check", &st);
    if (!rc) {
        int step = sqlite3_step(st);
        const char *res = step == SQLITE_ROW ? (const char *)sqlite3_column_text(st, 0) : NULL;
        if (!res || strcmp(res, "ok")) {
            afv_snprintf(c.err, sizeof(c.err), "integrity_check: %s", res ? "not ok" : sqlite3_errmsg(c.db));
            rc = AFV_E_SYNC_LOCAL;
        }
        sqlite3_finalize(st);
    }
    if (!rc)
        rc = check_schema(&c);
    for (size_t i = 0; i < sizeof(json_columns) / sizeof(json_columns[0]) && !rc; i++)
        rc = afv_col_scan(&c, json_columns[i], no_op, NULL);
    if (!rc) /* rslib full_download: "update col set ls=mod" */
        rc = exec(&c, "UPDATE col SET ls = mod");
    if (rc)
        afv_snprintf(why, cap, "%s", c.err);
    afv_col_close(&c);
    return rc;
}

/* ---------------- text ---------------- */

static int lower_ascii(int ch)
{
    return ch >= 'A' && ch <= 'Z' ? ch + 32 : ch;
}

/* s (n bytes left) starts with the ASCII word w, case folded */
static int starts_ci(const char *s, size_t n, const char *w)
{
    size_t k = strlen(w);
    if (n < k)
        return 0;
    for (size_t i = 0; i < k; i++)
        if (lower_ascii((unsigned char)s[i]) != w[i])
            return 0;
    return 1;
}

static const char *find_ci(const char *s, size_t n, const char *w)
{
    size_t k = strlen(w);
    for (size_t i = 0; i + k <= n; i++)
        if (starts_ci(s + i, n - i, w))
            return s + i;
    return NULL;
}

static int is_word(int ch)
{
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_';
}

typedef struct {
    char *out;
    size_t n, cap;
} Text;

static void tput(Text *t, const char *p, size_t n)
{
    for (size_t i = 0; i < n && t->n + 1 < t->cap; i++)
        t->out[t->n++] = p[i];
}

static void tput_utf8(Text *t, uint32_t u)
{
    char b[4];
    size_t n;
    if (u == 0xA0)
        u = ' '; /* rslib decode_entities: no-break space as a space */
    if (u < 0x80)
        b[0] = (char)u, n = 1;
    else if (u < 0x800)
        b[0] = (char)(0xC0 | u >> 6), b[1] = (char)(0x80 | (u & 0x3F)), n = 2;
    else if (u < 0x10000)
        b[0] = (char)(0xE0 | u >> 12), b[1] = (char)(0x80 | (u >> 6 & 0x3F)), b[2] = (char)(0x80 | (u & 0x3F)),
        n = 3;
    else
        b[0] = (char)(0xF0 | u >> 18), b[1] = (char)(0x80 | (u >> 12 & 0x3F)),
        b[2] = (char)(0x80 | (u >> 6 & 0x3F)), b[3] = (char)(0x80 | (u & 0x3F)), n = 4;
    tput(t, b, n);
}

/* A media tag's file name (src= or data=, quoted or not): its start and length, or 0. */
static size_t media_name(const char *tag, size_t n, const char **name)
{
    for (size_t i = 1; i + 4 < n; i++) {
        size_t at;
        char q;
        if (is_word((unsigned char)tag[i - 1])) /* rslib: \b(?:src|data)\b= */
            continue;
        if (starts_ci(tag + i, n - i, "src="))
            at = i + 4;
        else if (starts_ci(tag + i, n - i, "data="))
            at = i + 5;
        else
            continue;
        if (at >= n)
            return 0;
        q = tag[at];
        if (q == '"' || q == '\'') {
            const char *end = (const char *)memchr(tag + at + 1, q, n - at - 1);
            if (!end || end == tag + at + 1)
                return 0;
            *name = tag + at + 1;
            return (size_t)(end - *name);
        }
        {
            size_t e = at;
            while (e < n && tag[e] != ' ' && tag[e] != '>')
                e++;
            *name = tag + at;
            return e - at;
        }
    }
    return 0;
}

size_t afv_col_strip_html(const char *s, size_t n, char *out, size_t cap)
{
    Text t = {out, 0, cap};
    size_t i = 0;
    if (!cap)
        return 0;
    while (i < n) {
        char ch = s[i];
        if (ch == '<') {
            const char *end;
            if (starts_ci(s + i, n - i, "<!--") && (end = find_ci(s + i + 4, n - i - 4, "-->"))) {
                i = (size_t)(end - s) + 3;
                continue;
            }
            if ((starts_ci(s + i, n - i, "<style") && (end = find_ci(s + i, n - i, "</style>"))) ||
                (starts_ci(s + i, n - i, "<script") && (end = find_ci(s + i, n - i, "</script>")))) {
                const char *gt = (const char *)memchr(end, '>', n - (size_t)(end - s));
                i = (size_t)(gt - s) + 1;
                continue;
            }
            if ((end = (const char *)memchr(s + i, '>', n - i))) {
                size_t len = (size_t)(end - (s + i)) + 1;
                const char *name;
                size_t nl;
                if ((starts_ci(s + i + 1, n - i - 1, "img") || starts_ci(s + i + 1, n - i - 1, "audio") ||
                     starts_ci(s + i + 1, n - i - 1, "video") || starts_ci(s + i + 1, n - i - 1, "object") ||
                     starts_ci(s + i + 1, n - i - 1, "source")) &&
                    (nl = media_name(s + i, len, &name))) {
                    tput(&t, " ", 1); /* rslib: " ${1}${2}${3} " */
                    tput(&t, name, nl);
                    tput(&t, " ", 1);
                }
                i += len;
                continue;
            }
        }
        if (ch == '&') { /* the frequent entities; an unknown one stays as it is */
            static const struct { const char *name; uint32_t u; } ents[] = {
                {"&amp;", '&'}, {"&lt;", '<'}, {"&gt;", '>'}, {"&quot;", '"'}, {"&apos;", '\''}, {"&nbsp;", 0xA0},
            };
            size_t k;
            for (k = 0; k < sizeof(ents) / sizeof(ents[0]); k++)
                if (starts_ci(s + i, n - i, ents[k].name)) {
                    tput_utf8(&t, ents[k].u);
                    i += strlen(ents[k].name);
                    break;
                }
            if (k < sizeof(ents) / sizeof(ents[0]))
                continue;
            if (i + 3 < n && s[i + 1] == '#') {
                size_t j = i + 2;
                uint32_t u = 0;
                int hexa = s[j] == 'x' || s[j] == 'X', digits = 0;
                if (hexa)
                    j++;
                for (; j < n && digits < 8; j++, digits++) {
                    int c2 = (unsigned char)s[j], d;
                    if (c2 >= '0' && c2 <= '9')
                        d = c2 - '0';
                    else if (hexa && lower_ascii(c2) >= 'a' && lower_ascii(c2) <= 'f')
                        d = lower_ascii(c2) - 'a' + 10;
                    else
                        break;
                    u = u * (hexa ? 16u : 10u) + (uint32_t)d;
                }
                if (digits && j < n && s[j] == ';' && u && u < 0x110000 && (u < 0xD800 || u > 0xDFFF)) {
                    tput_utf8(&t, u);
                    i = j + 1;
                    continue;
                }
            }
        }
        tput(&t, &ch, 1);
        i++;
    }
    out[t.n] = '\0';
    return t.n;
}

uint32_t afv_col_field_checksum(const char *text, size_t n)
{
    br_sha1_context c;
    uint8_t d[20];
    br_sha1_init(&c);
    br_sha1_update(&c, text, n);
    br_sha1_out(&c, d);
    return (uint32_t)d[0] << 24 | (uint32_t)d[1] << 16 | (uint32_t)d[2] << 8 | d[3];
}
