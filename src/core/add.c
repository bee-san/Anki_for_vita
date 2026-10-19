#include "add.h"

#include <stdlib.h>
#include <string.h>

#include "bearssl.h"
#include "errors.h"
#include "jstream.h"
#include "port.h"
#include "sqlite3.h"

#define FNAME_MAX 96
#define REQ_MAX 32
#define CACHE 4

/* What a note type's schema-11 JSON says that adding a note needs. */
typedef struct {
    int64_t id;
    char name[256];
    int type, sortf, nflds, ntmpls;
    char fname[AFV_ADD_FIELDS_MAX][FNAME_MAX];
    int n_req;
    struct {
        int ord, all;
        uint64_t mask; /* the fields, as bits */
    } req[REQ_MAX];
    int has_req;
} NtInfo;

static int lower(int c)
{
    return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

static int same_name(const char *a, const char *b)
{
    for (; *a && *b; a++, b++)
        if (lower((unsigned char)*a) != lower((unsigned char)*b))
            return 0;
    return *a == *b;
}

/* ---- a note type's JSON ---- */

static int read_i(AfvJp *p, int64_t *v)
{
    AfvJpTok t = afv_jp_next(p);
    return t == AFV_JP_NUM && !afv_jp_int(p, v) ? 0 : AFV_E_PARSE;
}

static int parse_flds(AfvJp *p, NtInfo *nt)
{
    AfvJpTok t = afv_jp_next(p);
    int more;
    if (t != AFV_JP_ARR)
        return AFV_E_PARSE;
    while ((more = afv_jp_array_next(p)) == 1) {
        char name[FNAME_MAX] = "";
        int64_t ord = nt->nflds;
        if (afv_jp_next(p) != AFV_JP_OBJ)
            return AFV_E_PARSE;
        for (;;) {
            t = afv_jp_next(p);
            if (t == AFV_JP_OBJ_END)
                break;
            if (t != AFV_JP_KEY)
                return AFV_E_PARSE;
            if (afv_jp_str_is(p, "name")) {
                if (afv_jp_next(p) != AFV_JP_STR || p->trunc || p->str_len >= FNAME_MAX)
                    return AFV_E_PARSE;
                memcpy(name, p->str, p->str_len + 1);
            } else if (afv_jp_str_is(p, "ord")) {
                if (read_i(p, &ord))
                    return AFV_E_PARSE;
            } else if (afv_jp_skip(p)) {
                return AFV_E_PARSE;
            }
        }
        if (nt->nflds >= AFV_ADD_FIELDS_MAX || ord != nt->nflds)
            return AFV_E_SYNC_TOO_LARGE; /* (fields out of order, or over 64) */
        memcpy(nt->fname[nt->nflds++], name, sizeof(name));
    }
    return more < 0 ? AFV_E_PARSE : 0;
}

/* "req": [[ord, "any"|"all"|"none", [field, ...]], ...] (rslib's legacy card requirements) */
static int parse_req(AfvJp *p, NtInfo *nt)
{
    AfvJpTok t = afv_jp_next(p);
    int more;
    if (t == AFV_JP_NULL)
        return 0;
    if (t != AFV_JP_ARR)
        return AFV_E_PARSE;
    nt->has_req = 1;
    while ((more = afv_jp_array_next(p)) == 1) {
        int64_t ord, f;
        int all = 0, none = 0, inner;
        uint64_t mask = 0;
        if (afv_jp_next(p) != AFV_JP_ARR || read_i(p, &ord) || afv_jp_next(p) != AFV_JP_STR)
            return AFV_E_PARSE;
        all = afv_jp_str_is(p, "all");
        none = afv_jp_str_is(p, "none");
        if (afv_jp_next(p) != AFV_JP_ARR)
            return AFV_E_PARSE;
        while ((inner = afv_jp_array_next(p)) == 1) {
            if (read_i(p, &f))
                return AFV_E_PARSE;
            if (f >= 0 && f < 64)
                mask |= (uint64_t)1 << f;
        }
        if (inner < 0 || afv_jp_next(p) != AFV_JP_ARR_END)
            return AFV_E_PARSE;
        if (nt->n_req < REQ_MAX && !none) {
            nt->req[nt->n_req].ord = (int)ord;
            nt->req[nt->n_req].all = all;
            nt->req[nt->n_req].mask = mask;
            nt->n_req++;
        }
    }
    return more < 0 ? AFV_E_PARSE : 0;
}

static int parse_notetype(const char *json, size_t n, NtInfo *nt)
{
    AfvJp p;
    char str[512];
    memset(nt, 0, sizeof(*nt));
    afv_jp_init_mem(&p, json, n, str, sizeof(str));
    if (afv_jp_next(&p) != AFV_JP_OBJ)
        return AFV_E_PARSE;
    for (;;) {
        AfvJpTok t = afv_jp_next(&p);
        int64_t v;
        int rc = 0;
        if (t == AFV_JP_OBJ_END)
            break;
        if (t != AFV_JP_KEY)
            return AFV_E_PARSE;
        if (afv_jp_str_is(&p, "id")) {
            rc = read_i(&p, &nt->id);
        } else if (afv_jp_str_is(&p, "type") || afv_jp_str_is(&p, "sortf")) {
            int is_type = p.str[0] == 't';
            if (!(rc = read_i(&p, &v))) {
                if (is_type)
                    nt->type = (int)v;
                else
                    nt->sortf = (int)v;
            }
        } else if (afv_jp_str_is(&p, "name")) {
            if (afv_jp_next(&p) != AFV_JP_STR || p.trunc || p.str_len >= sizeof(nt->name))
                return AFV_E_PARSE;
            memcpy(nt->name, p.str, p.str_len + 1);
        } else if (afv_jp_str_is(&p, "flds")) {
            rc = parse_flds(&p, nt);
        } else if (afv_jp_str_is(&p, "req")) {
            rc = parse_req(&p, nt);
        } else if (afv_jp_str_is(&p, "tmpls")) {
            AfvJpTok a = afv_jp_next(&p);
            int more;
            if (a != AFV_JP_ARR)
                return AFV_E_PARSE;
            while ((more = afv_jp_array_next(&p)) == 1) {
                if (afv_jp_skip(&p))
                    return AFV_E_PARSE;
                nt->ntmpls++;
            }
            if (more < 0)
                return AFV_E_PARSE;
        } else {
            rc = afv_jp_skip(&p);
        }
        if (rc)
            return rc;
    }
    if (!nt->id || !nt->nflds || nt->sortf < 0 || nt->sortf >= nt->nflds)
        return AFV_E_PARSE;
    return 0;
}

/* ---- finding the note type and the deck in the col row ---- */

typedef struct {
    int64_t id;
    const char *name;
    AfvArena *a;
    char *raw; /* the found member's JSON, copied */
    size_t raw_len;
    int by_name;
} Find;

static int find_nt(void *ud, const AfvColMember *m)
{
    Find *f = (Find *)ud;
    int hit = 0;
    if (!m->is_object)
        return 0;
    if (f->id && m->has_id && m->id == f->id)
        hit = 2;
    else if (!f->raw && f->name && !m->name_trunc && same_name(m->name, f->name))
        hit = 1;
    if (hit) {
        if (!(f->raw = afv_arena_strndup(f->a, m->raw, m->raw_len)))
            return AFV_E_OOM;
        f->raw_len = m->raw_len;
        f->by_name = hit == 1;
        if (hit == 2)
            return 1; /* the id wins over a name */
    }
    return 0;
}

typedef struct {
    const char *name;
    int64_t id;
    int found;
    int64_t want_id; /* a new deck's id must be free */
    int id_taken;
} FindDeck;

static int find_deck(void *ud, const AfvColMember *m)
{
    FindDeck *f = (FindDeck *)ud;
    if (!m->is_object)
        return 0;
    if (m->has_id && m->id == f->want_id)
        f->id_taken = 1;
    if (!f->found && !m->name_trunc && same_name(m->name, f->name)) {
        f->found = 1;
        f->id = m->id;
    }
    return 0;
}

typedef struct {
    const char *tag;
    int found;
} FindTag;

static int find_tag(void *ud, const AfvColMember *m)
{
    FindTag *f = (FindTag *)ud;
    if (!m->key_trunc && same_name(m->key, f->tag)) {
        f->found = 1;
        return 1;
    }
    return 0;
}

/* ---- the batch ---- */

typedef struct {
    const AfvAddNote *notes;
    int *order; /* indices sorted by GUID */
    int n;
} Batch;

static const AfvAddNote *cmp_notes;

static int cmp_guid(const void *x, const void *y)
{
    return strcmp(cmp_notes[*(const int *)x].guid, cmp_notes[*(const int *)y].guid);
}

static int find_guid(const Batch *b, const char *guid)
{
    int lo = 0, hi = b->n - 1;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2, c = strcmp(b->notes[b->order[mid]].guid, guid);
        if (!c)
            return b->order[mid];
        if (c < 0)
            lo = mid + 1;
        else
            hi = mid - 1;
    }
    return -1;
}

static int valid_guid(const char *g)
{
    size_t n = strlen(g);
    if (!n || n > 32) /* docs/interface.md: at most 32 bytes of printable ASCII */
        return 0;
    for (size_t i = 0; i < n; i++)
        if ((unsigned char)g[i] < 0x21 || (unsigned char)g[i] == 0x7F)
            return 0;
    return 1;
}

static int field_empty(const char *html, char *scratch, size_t cap)
{
    size_t n = afv_col_strip_html(html, strlen(html), scratch, cap);
    for (size_t i = 0; i < n; i++)
        if (scratch[i] != ' ' && scratch[i] != '\t' && scratch[i] != '\n' && scratch[i] != '\r')
            return 0;
    return 1;
}

/* The JSON of a new deck, as Anki's schema 11 writes one (the keys rslib's DeckSchema11 reads). */
static int deck_json(AfvArena *a, int64_t id, const char *name, int64_t mod, char **out, size_t *len)
{
    AfvArenaSink s;
    afv_arena_sink_init(&s, a, 4096);
    afv_sink_puts(&s.sink, "{\"id\":");
    afv_sink_i64(&s.sink, id);
    afv_sink_puts(&s.sink, ",\"mod\":");
    afv_sink_i64(&s.sink, mod);
    afv_sink_puts(&s.sink, ",\"name\":");
    afv_sink_jstr(&s.sink, name, strlen(name));
    afv_sink_puts(&s.sink, ",\"usn\":-1,\"lrnToday\":[0,0],\"revToday\":[0,0],\"newToday\":[0,0],\"timeToday\":[0,0],"
                           "\"collapsed\":false,\"browserCollapsed\":false,\"desc\":\"\",\"dyn\":0,\"conf\":1,"
                           "\"extendNew\":0,\"extendRev\":0}");
    if (s.sink.err)
        return s.sink.err;
    *out = (char *)s.data;
    *len = s.len;
    return 0;
}

typedef struct {
    int64_t next_pos;
    int found;
} NextPos;

static int find_next_pos(void *ud, const AfvColMember *m)
{
    NextPos *np = (NextPos *)ud;
    if (!m->key_trunc && !strcmp(m->key, "nextPos")) {
        char num[24];
        size_t k = m->raw_len < sizeof(num) - 1 ? m->raw_len : sizeof(num) - 1;
        memcpy(num, m->raw, k);
        num[k] = '\0';
        np->next_pos = strtoll(num, NULL, 10);
        np->found = 1;
        return 1;
    }
    return 0;
}

static int exists_id(AfvCol *c, const char *sql, int64_t id, int *yes)
{
    sqlite3_stmt *st;
    int rc = sqlite3_prepare_v2(c->db, sql, -1, &st, NULL);
    if (rc != SQLITE_OK)
        return AFV_E_SYNC_LOCAL;
    sqlite3_bind_int64(st, 1, id);
    rc = sqlite3_step(st);
    *yes = rc == SQLITE_ROW;
    sqlite3_finalize(st);
    return rc == SQLITE_ROW || rc == SQLITE_DONE ? 0 : AFV_E_SYNC_LOCAL;
}

/* A free id from want upward (rslib: a millisecond time made unique). */
static int free_id(AfvCol *c, const char *sql, int64_t want, int64_t *out)
{
    for (int tries = 0; tries < 100000; tries++) {
        int taken, rc = exists_id(c, sql, want, &taken);
        if (rc)
            return rc;
        if (!taken) {
            *out = want;
            return 0;
        }
        want++;
    }
    return AFV_E_SYNC_LOCAL;
}

/* A duplicate: a note of the type whose listed fields all match (HTML stripped). Its candidates
 * come from the first field's checksum index when that field is listed, else from every note of
 * the type (one pass, a row at a time). 1, 0, or < 0. */
static int is_duplicate(AfvCol *c, AfvArena *a, const NtInfo *nt, const char *const *vals, const int *idx, int n_idx,
                        int64_t *dup_nid)
{
    size_t mark = afv_arena_mark(a);
    char *key[4];
    size_t key_len[4];
    sqlite3_stmt *st;
    int rc, found = 0, by_csum = 0;
    for (int k = 0; k < n_idx; k++) {
        size_t n = strlen(vals[idx[k]]);
        if (!(key[k] = (char *)afv_arena_alloc(a, n + 1)))
            return AFV_E_OOM;
        key_len[k] = afv_col_strip_html(vals[idx[k]], n, key[k], n + 1);
        by_csum |= idx[k] == 0;
    }
    rc = sqlite3_prepare_v2(c->db,
                            by_csum ? "SELECT id, flds FROM notes WHERE csum = ?1 AND mid = ?2"
                                    : "SELECT id, flds FROM notes WHERE mid = ?2",
                            -1, &st, NULL);
    if (rc != SQLITE_OK) {
        afv_arena_release(a, mark);
        return AFV_E_SYNC_LOCAL;
    }
    if (by_csum) {
        int first = 0;
        for (int k = 0; k < n_idx; k++)
            if (idx[k] == 0)
                first = k;
        sqlite3_bind_int64(st, 1, (int64_t)afv_col_field_checksum(key[first], key_len[first]));
    }
    sqlite3_bind_int64(st, 2, nt->id);
    while (!found && (rc = sqlite3_step(st)) == SQLITE_ROW) {
        const char *flds = (const char *)sqlite3_column_text(st, 1);
        size_t len = (size_t)sqlite3_column_bytes(st, 1), inner = afv_arena_mark(a);
        const char *f[AFV_ADD_FIELDS_MAX];
        size_t fl[AFV_ADD_FIELDS_MAX];
        int nf = 0, same = 1;
        const char *start = flds;
        if (!flds)
            continue;
        for (size_t i = 0; i <= len && nf < AFV_ADD_FIELDS_MAX; i++)
            if (i == len || flds[i] == 0x1F) {
                f[nf] = start;
                fl[nf++] = (size_t)(flds + i - start);
                start = flds + i + 1;
            }
        for (int k = 0; k < n_idx && same; k++) {
            char *t;
            size_t m;
            if (idx[k] >= nf || !(t = (char *)afv_arena_alloc(a, fl[idx[k]] + 1))) {
                same = 0;
                break;
            }
            m = afv_col_strip_html(f[idx[k]], fl[idx[k]], t, fl[idx[k]] + 1);
            same = m == key_len[k] && !memcmp(t, key[k], m);
        }
        if (same) {
            found = 1;
            *dup_nid = sqlite3_column_int64(st, 0);
        }
        afv_arena_release(a, inner);
    }
    sqlite3_finalize(st);
    afv_arena_release(a, mark);
    if (!found && rc != SQLITE_DONE)
        return AFV_E_SYNC_LOCAL;
    return found;
}

typedef struct {
    int64_t key_id;
    const char *key_name; /* (the producer's strings: the batch's) */
    NtInfo info;
    int ok;
} NtCache;

typedef struct {
    const char *name;
    int64_t id;
} DeckCache;

static int resolve_notetype(AfvCol *c, AfvArena *a, const AfvAddNote *n, NtCache *cache, int *nc, int64_t now,
                            const NtInfo **out)
{
    Find f;
    size_t mark;
    int rc;
    for (int i = 0; i < *nc; i++)
        if (cache[i].key_id == n->notetype_id &&
            (!n->notetype_name == !cache[i].key_name &&
             (!n->notetype_name || !strcmp(n->notetype_name, cache[i].key_name)))) {
            *out = cache[i].ok ? &cache[i].info : NULL;
            return cache[i].ok ? 0 : AFV_E_SYNC_STATE;
        }
    mark = afv_arena_mark(a);
    memset(&f, 0, sizeof(f));
    f.id = n->notetype_id;
    f.name = n->notetype_name;
    f.a = a;
    if ((rc = afv_col_scan(c, "models", find_nt, &f)))
        return rc;
    if (*nc >= CACHE)
        *nc = 0; /* (a batch with more note types than this rereads them) */
    cache[*nc].key_id = n->notetype_id;
    cache[*nc].key_name = n->notetype_name;
    cache[*nc].ok = 0;
    if (f.raw) {
        rc = parse_notetype(f.raw, f.raw_len, &cache[*nc].info);
    } else if (n->notetype_json) {
        /* neither: the producer's note type, added as a new one (pending, a usn of -1) */
        rc = parse_notetype(n->notetype_json, n->notetype_json_len, &cache[*nc].info);
        if (!rc) {
            char key[24];
            afv_snprintf(key, sizeof(key), "%lld", (long long)cache[*nc].info.id);
            {
                Find g;
                memset(&g, 0, sizeof(g));
                g.id = cache[*nc].info.id;
                g.a = a;
                if ((rc = afv_col_scan(c, "models", find_nt, &g)) == 0 && g.raw)
                    rc = AFV_E_SYNC_STATE; /* its id is another note type's */
            }
            if (!rc)
                rc = afv_col_put_member(c, a, "models", key, n->notetype_json, n->notetype_json_len);
        }
    } else {
        rc = AFV_E_SYNC_STATE; /* no such note type, and nothing to add */
    }
    afv_arena_release(a, mark);
    if (!rc && cache[*nc].info.type != 0)
        rc = AFV_E_SYNC_STATE; /* a cloze note type: its cards come from cloze numbers */
    cache[*nc].ok = !rc;
    *out = rc ? NULL : &cache[*nc].info;
    (*nc)++;
    return rc;
}

static int resolve_deck(AfvCol *c, AfvArena *a, const AfvAddNote *n, DeckCache *cache, int *nd, int64_t now,
                        int64_t *did)
{
    FindDeck f;
    int rc;
    for (int i = 0; i < *nd; i++)
        if (!strcmp(cache[i].name, n->deck)) {
            *did = cache[i].id;
            return 0;
        }
    memset(&f, 0, sizeof(f));
    f.name = n->deck;
    f.want_id = n->deck_id ? n->deck_id : now * 1000;
    if ((rc = afv_col_scan(c, "decks", find_deck, &f)))
        return rc;
    if (!f.found) {
        size_t mark = afv_arena_mark(a);
        char key[24], *json;
        size_t len;
        int64_t id = f.want_id;
        while (f.id_taken) { /* (another deck has the id: the next free one) */
            f.id_taken = 0;
            f.want_id = ++id;
            if ((rc = afv_col_scan(c, "decks", find_deck, &f)))
                return rc;
        }
        afv_snprintf(key, sizeof(key), "%lld", (long long)id);
        if ((rc = deck_json(a, id, n->deck, now, &json, &len)) ||
            (rc = afv_col_put_member(c, a, "decks", key, json, len))) {
            afv_arena_release(a, mark);
            return rc;
        }
        afv_arena_release(a, mark);
        f.id = id;
    }
    if (*nd < CACHE) {
        cache[*nd].name = n->deck;
        cache[*nd].id = f.id;
        (*nd)++;
    }
    *did = f.id;
    return 0;
}

/* " a b " (rslib join_tags), each tag registered in col.tags (pending) when it is new. */
static int note_tags(AfvCol *c, AfvArena *a, const char *tags, char **out)
{
    AfvArenaSink s;
    const char *p = tags;
    int n = 0, rc;
    size_t mark;
    afv_arena_sink_init(&s, a, strlen(tags) + 3);
    while (*p) {
        const char *start;
        size_t len;
        while (*p == ' ')
            p++;
        if (!*p)
            break;
        start = p;
        while (*p && *p != ' ')
            p++;
        len = (size_t)(p - start);
        afv_sink_put(&s.sink, " ", 1);
        afv_sink_put(&s.sink, start, len);
        n++;
    }
    if (n)
        afv_sink_put(&s.sink, " ", 1);
    afv_sink_put(&s.sink, "", 1);
    if (s.sink.err)
        return s.sink.err;
    *out = (char *)s.data; /* (never NULL: the NUL went in) */
    mark = afv_arena_mark(a);
    for (p = *out; *p;) {
        char tag[256];
        const char *start;
        size_t len;
        FindTag f;
        while (*p == ' ')
            p++;
        if (!*p)
            break;
        start = p;
        while (*p && *p != ' ')
            p++;
        len = (size_t)(p - start);
        if (len >= sizeof(tag))
            continue;
        memcpy(tag, start, len);
        tag[len] = '\0';
        f.tag = tag;
        f.found = 0;
        if ((rc = afv_col_scan(c, "tags", find_tag, &f)))
            return rc;
        if (!f.found && (rc = afv_col_put_member(c, a, "tags", tag, "-1", 2)))
            return rc;
        afv_arena_release(a, mark);
    }
    return 0;
}

static int add_one(AfvCol *c, AfvArena *a, const AfvAddNote *n, int64_t now, NtCache *ntc, int *nnt,
                   DeckCache *dc, int *nd, int64_t *next_pos, AfvAddResult *r)
{
    const NtInfo *nt;
    const char *vals[AFV_ADD_FIELDS_MAX];
    char scratch[64];
    AfvArenaSink fl;
    sqlite3_stmt *st;
    int64_t did, nid, created = n->created > 0 ? n->created : now;
    char *tags, *sfld, *first;
    size_t sl, fl0;
    int rc, dup_idx[4], n_dup = 0;
    if ((rc = resolve_notetype(c, a, n, ntc, nnt, now, &nt))) {
        afv_snprintf(r->message, sizeof(r->message), rc == AFV_E_SYNC_STATE ? "unknown note type (no valid definition), or a cloze one" : "the note type could not be read");
        return rc == AFV_E_SYNC_STATE || rc == AFV_E_PARSE ? AFV_E_SYNC_STATE : rc;
    }
    for (int f = 0; f < nt->nflds; f++)
        vals[f] = "";
    for (int i = 0; i < n->n_fields; i++) { /* by name (docs/interface.md: an unknown one rejects the note) */
        int found = 0;
        for (int f = 0; f < nt->nflds && !found; f++)
            if (!strcmp(nt->fname[f], n->fields[i].name)) {
                vals[f] = n->fields[i].value ? n->fields[i].value : "";
                found = 1;
            }
        if (!found) {
            afv_snprintf(r->message, sizeof(r->message), "the note type has no field named in the note");
            return AFV_E_SYNC_STATE;
        }
    }
    for (int k = 0; k < n->n_dup && k < 4; k++) {
        int found = -1;
        for (int f = 0; f < nt->nflds; f++)
            if (!strcmp(nt->fname[f], n->dup_fields[k]))
                found = f;
        if (found < 0) {
            afv_snprintf(r->message, sizeof(r->message), "a duplicate_check field is not the note type's");
            return AFV_E_SYNC_STATE;
        }
        dup_idx[n_dup++] = found;
    }
    if (n_dup) {
        int64_t dup_nid = 0;
        if ((rc = is_duplicate(c, a, nt, vals, dup_idx, n_dup, &dup_nid)) < 0)
            return rc;
        if (rc) {
            r->result = AFV_ADD_DUPLICATE;
            r->nid = dup_nid;
            return 0;
        }
    }
    if ((rc = resolve_deck(c, a, n, dc, nd, now, &did)))
        return rc;
    /* the note: its id a millisecond time, unique (rslib), its fields in the note type's order */
    if ((rc = free_id(c, "SELECT 1 FROM notes WHERE id = ?1", created * 1000, &nid)))
        return rc;
    afv_arena_sink_init(&fl, a, 8u * 1024u * 1024u);
    for (int f = 0; f < nt->nflds; f++) {
        if (f)
            afv_sink_put(&fl.sink, "\x1f", 1);
        for (const char *p = vals[f]; *p; p++) /* (a separator inside a value: a space) */
            afv_sink_put(&fl.sink, *p == 0x1F ? " " : p, 1);
    }
    if (fl.sink.err)
        return fl.sink.err;
    sl = strlen(vals[nt->sortf]);
    fl0 = strlen(vals[0]);
    sfld = (char *)afv_arena_alloc(a, sl + 1);
    first = (char *)afv_arena_alloc(a, fl0 + 1);
    if (!sfld || !first)
        return AFV_E_OOM;
    sl = afv_col_strip_html(vals[nt->sortf], sl, sfld, sl + 1);
    fl0 = afv_col_strip_html(vals[0], fl0, first, fl0 + 1);
    if ((rc = note_tags(c, a, n->tags ? n->tags : "", &tags)))
        return rc;
    if (sqlite3_prepare_v2(c->db,
                           "INSERT INTO notes (id, guid, mid, mod, usn, tags, flds, sfld, csum, flags, data)"
                           " VALUES (?1, ?2, ?3, ?4, -1, ?5, ?6, ?7, ?8, 0, '')",
                           -1, &st, NULL) != SQLITE_OK)
        return AFV_E_SYNC_LOCAL;
    sqlite3_bind_int64(st, 1, nid);
    sqlite3_bind_text(st, 2, n->guid, -1, SQLITE_STATIC);
    sqlite3_bind_int64(st, 3, nt->id);
    sqlite3_bind_int64(st, 4, created);
    sqlite3_bind_text(st, 5, tags, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 6, fl.data ? (const char *)fl.data : "", fl.data ? (int)fl.len : 0, SQLITE_STATIC);
    sqlite3_bind_text(st, 7, sfld, (int)sl, SQLITE_STATIC);
    sqlite3_bind_int64(st, 8, (int64_t)afv_col_field_checksum(first, fl0));
    rc = sqlite3_step(st);
    sqlite3_finalize(st);
    if (rc != SQLITE_DONE)
        return AFV_E_SYNC_LOCAL;
    /* its cards: each template whose requirements the fields meet (none known: the first) */
    for (int t = 0; t < (nt->has_req ? nt->n_req : 1); t++) {
        int ord = nt->has_req ? nt->req[t].ord : 0, make = !nt->has_req;
        int64_t cid;
        if (nt->has_req) {
            int any = 0, all = 1;
            for (int f = 0; f < nt->nflds && f < 64; f++)
                if (nt->req[t].mask >> f & 1) {
                    int empty = field_empty(vals[f], scratch, sizeof(scratch));
                    any |= !empty;
                    all &= !empty;
                }
            make = nt->req[t].all ? all && nt->req[t].mask : any;
        }
        if (!make)
            continue;
        if ((rc = free_id(c, "SELECT 1 FROM cards WHERE id = ?1", nid + ord, &cid)))
            return rc;
        if (sqlite3_prepare_v2(c->db,
                               "INSERT INTO cards (id, nid, did, ord, mod, usn, type, queue, due, ivl, factor, reps,"
                               " lapses, left, odue, odid, flags, data) VALUES (?1, ?2, ?3, ?4, ?5, -1, 0, 0, ?6, 0, 0,"
                               " 0, 0, 0, 0, 0, 0, '')",
                               -1, &st, NULL) != SQLITE_OK)
            return AFV_E_SYNC_LOCAL;
        sqlite3_bind_int64(st, 1, cid);
        sqlite3_bind_int64(st, 2, nid);
        sqlite3_bind_int64(st, 3, did);
        sqlite3_bind_int(st, 4, ord);
        sqlite3_bind_int64(st, 5, now);
        sqlite3_bind_int64(st, 6, (*next_pos)++);
        rc = sqlite3_step(st);
        sqlite3_finalize(st);
        if (rc != SQLITE_DONE)
            return AFV_E_SYNC_LOCAL;
        r->cards++;
    }
    r->result = AFV_ADD_ADDED;
    r->nid = nid;
    return 0;
}

int afv_add_notes(AfvCol *c, AfvArena *a, const AfvAddNote *notes, int n, int64_t now, AfvAddResult *res)
{
    size_t mark = afv_arena_mark(a);
    Batch b;
    NtCache *ntc;
    DeckCache dc[CACHE];
    NextPos np = {1, 0};
    sqlite3_stmt *st;
    int rc, nnt = 0, nd = 0, added = 0;
    if (n < 0 || n > AFV_ADD_BATCH_MAX)
        return AFV_E_SYNC_TOO_LARGE;
    memset(res, 0, sizeof(*res) * (size_t)n);
    if (!n)
        return 0;
    b.notes = notes;
    b.n = n;
    b.order = (int *)afv_arena_alloc(a, sizeof(int) * (size_t)n);
    ntc = (NtCache *)afv_arena_alloc(a, sizeof(NtCache) * CACHE);
    if (!b.order || !ntc)
        return AFV_E_OOM;
    for (int i = 0; i < n; i++) {
        b.order[i] = i;
        if (!notes[i].guid || !valid_guid(notes[i].guid) || !notes[i].deck || !notes[i].deck[0]) {
            res[i].rc = AFV_E_PARSE;
            afv_snprintf(res[i].message, sizeof(res[i].message), "the note's guid or deck is missing or invalid");
        }
    }
    cmp_notes = notes;
    qsort(b.order, (size_t)n, sizeof(int), cmp_guid);
    /* one scan of the collection's GUIDs (no index on notes.guid in schema 11) */
    if (sqlite3_prepare_v2(c->db, "SELECT id, guid FROM notes", -1, &st, NULL) != SQLITE_OK)
        return AFV_E_SYNC_LOCAL;
    while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
        const char *g = (const char *)sqlite3_column_text(st, 1);
        int i = g ? find_guid(&b, g) : -1;
        if (i >= 0 && !res[i].rc) {
            res[i].result = AFV_ADD_PRESENT;
            res[i].nid = sqlite3_column_int64(st, 0);
        }
    }
    sqlite3_finalize(st);
    if (rc != SQLITE_DONE)
        return AFV_E_SYNC_LOCAL;
    if ((rc = afv_col_begin(c)))
        return rc;
    if ((rc = afv_col_scan(c, "conf", find_next_pos, &np)))
        goto fail;
    for (int i = 0; i < n; i++) {
        size_t inner = afv_arena_mark(a);
        if (res[i].rc || res[i].result)
            continue;
        /* the same GUID twice in one batch: the first is added, the next is present */
        for (int k = 0; k < i; k++)
            if (!strcmp(notes[k].guid, notes[i].guid) && res[k].result) {
                res[i].result = AFV_ADD_PRESENT;
                res[i].nid = res[k].nid;
            }
        if (res[i].result)
            continue;
        rc = add_one(c, a, &notes[i], now, ntc, &nnt, dc, &nd, &np.next_pos, &res[i]);
        afv_arena_release(a, inner);
        if (rc == AFV_E_SYNC_STATE || rc == AFV_E_PARSE) { /* this note only */
            res[i].rc = rc;
            res[i].result = 0;
            continue;
        }
        if (rc)
            goto fail;
        added += res[i].result == AFV_ADD_ADDED;
    }
    if (added) {
        char num[24];
        afv_snprintf(num, sizeof(num), "%lld", (long long)np.next_pos);
        if ((rc = afv_col_put_member(c, a, "conf", "nextPos", num, strlen(num))) ||
            (rc = afv_col_set_mod(c, now * 1000)))
            goto fail;
    }
    if ((rc = afv_col_commit(c)))
        goto fail;
    afv_arena_release(a, mark);
    return 0;
fail:
    afv_col_rollback(c);
    for (int i = 0; i < n; i++)
        if (res[i].result == AFV_ADD_ADDED)
            res[i].result = 0, res[i].rc = rc;
    afv_arena_release(a, mark);
    return rc;
}

void afv_add_derive_guid(const char *client, const char *id, char out[16])
{
    static const char table[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789"
                                "!#$%&()*+,-./:;<=>?@[]^_`{|}~";
    br_sha256_context h;
    uint8_t d[32];
    uint64_t v = 0;
    char rev[16];
    int n = 0;
    br_sha256_init(&h);
    br_sha256_update(&h, client, strlen(client));
    br_sha256_update(&h, ":", 1);
    br_sha256_update(&h, id, strlen(id));
    br_sha256_out(&h, d);
    for (int i = 0; i < 8; i++)
        v = v << 8 | d[i];
    do { /* (Anki's base91, as rslib's to_base_n) */
        rev[n++] = table[v % 91u];
        v /= 91u;
    } while (v);
    for (int i = 0; i < n; i++)
        out[i] = rev[n - 1 - i];
    out[n] = '\0';
}
