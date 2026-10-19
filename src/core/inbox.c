#include "inbox.h"

#include <stdlib.h>
#include <string.h>

#include "afv_index.h"
#include "afv_sha256.h"
#include "errors.h"
#include "jstream.h"
#include "names.h"
#include "port.h"

/* The arena kept free when a batch is full: what processing it may take at once (a media file, a
 * note type definition, the duplicate pass's keys and a result). */
#define HEADROOM (AFV_INBOX_MEDIA_MAX + AFV_INBOX_NOTETYPE_MAX + 1024u * 1024u)
#define DUP_GROUPS 8
#define AFV_PRIVATE_INBOX "private/inbox" /* the app's own record of each inbox note */
#define REPORT_FAILED 1 /* write_result: the record is written, its outbox report is not */

/* A note handed in. */
typedef struct {
    char client[AFV_CLIENT_MAX + 1], id[AFV_ID_MAX + 1], guid[40];
    const char *nt_name, *definition, *deck, *tags;
    int64_t nt_id, created;
    const char *fname[AFV_FIELDS_MAX], *fvalue[AFV_FIELDS_MAX];
    int n_fields;
    const char *media[AFV_INBOX_MEDIA_PER_NOTE];
    int n_media;
    const char *dup[AFV_INBOX_DUP_FIELDS];
    int n_dup;
    /* the outcome */
    int status;            /* S_* */
    int prev_added;        /* the outbox said "added" (not yet synced) before this run */
    int64_t nid;
    const char *message;
    /* the duplicate check */
    const AfvNotetype *nt;
    const char *ordered[AFV_FIELDS_MAX];
    int dup_idx[AFV_INBOX_DUP_FIELDS];
    char *dup_norm[AFV_INBOX_DUP_FIELDS];
    size_t dup_len[AFV_INBOX_DUP_FIELDS];
    int dup_ok;            /* the listed fields are each within AFV_INDEX_FIELD_MAX */
    uint64_t dup_hash;
    int dup_of;            /* an earlier note of the batch it duplicates, -1 none */
    int same_guid;         /* the duplicate pass met its own GUID: it is in the collection */
    int64_t dup_nid;       /* a note of the collection, with another GUID, with the same keys */
    int written;   /* its result is in the outbox already (this run) */
    int unknown_v;         /* "v" is not 1: an interface version this app does not know (left in place) */
    int recovering;        /* in the journal of a run that stopped while adding it, without a record */
    const char *nt_why;    /* the rule its note type definition breaks, or NULL */
    uint32_t media_replace; /* media[m]: the leftover of an add of this app that stopped (replaced) */
    int report_failed;     /* its record is written but not its report: its inbox file stays */
    int guid_present;      /* the collection has its GUID: exists (or ours), never a duplicate (F4) */
    uint32_t guid_hash;
} Note;

enum { S_NONE, S_ADDED, S_EXISTS, S_DUPLICATE, S_REJECTED };
static const char *const status_name[] = {"", "added", "exists", "duplicate", "rejected"};

static void say(const AfvInboxEnv *env, const char *fmt, ...)
{
    char line[200];
    va_list ap;
    if (!env->log)
        return;
    va_start(ap, fmt);
    afv_vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    env->log(env->log_ud, line);
}

static int path(char *out, size_t cap, const char *fmt, ...)
{
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = afv_vsnprintf(out, cap, fmt, ap);
    va_end(ap);
    return n < 0 || (size_t)n >= cap ? AFV_E_TOO_LARGE : 0;
}

/* ---------------- the GUID ---------------- */

void afv_inbox_derive_guid(const char *client, const char *id, char out[16])
{
    static const char table[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789"
                                "!#$%&()*+,-./:;<=>?@[]^_`{|}~";
    AfvSha256 h;
    uint8_t d[32];
    uint64_t v = 0;
    char rev[16];
    int n = 0;
    afv_sha256_init(&h);
    afv_sha256_update(&h, client, strlen(client));
    afv_sha256_update(&h, ":", 1);
    afv_sha256_update(&h, id, strlen(id));
    afv_sha256_final(&h, d);
    for (int i = 0; i < 8; i++)
        v = v << 8 | d[i];
    do {
        rev[n++] = table[v % 91u];
        v /= 91u;
    } while (v);
    for (int i = 0; i < n; i++)
        out[i] = rev[n - 1 - i];
    out[n] = '\0';
}

/* ---------------- a note's file ---------------- */

/* A string of the file with a NUL inside (\u0000): refused, as C strings would cut it short. */
static int has_nul(const AfvJp *p)
{
    return p->str_len && memchr(p->str, 0, p->str_len) != NULL;
}

/* The current string, copied (NULL: out of memory, or a NUL inside it). */
/* A tag as docs/interface.md has it: 1-100 bytes, no white space (U+0020, U+3000 and every other
 * Unicode White_Space), no control character. */
static int tag_ok(const char *s, size_t n)
{
    if (n < 1 || n > AFV_INBOX_TAG_MAX)
        return 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20 || c == 0x7F)
            return 0;
        if (c == 0xC2 && i + 1 < n && (unsigned char)s[i + 1] >= 0x80 && (unsigned char)s[i + 1] <= 0x9F)
            return 0; /* C1 controls */
    }
    return !afv_name_has_space(s, n); /* (no Unicode white space: the bridge splits tags on any, audit F7) */
}

static char *dup_str(AfvArena *a, const AfvJp *p)
{
    return has_nul(p) ? NULL : afv_arena_strndup(a, p->str, p->str_len);
}

static int printable_ascii(const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++)
        if ((unsigned char)s[i] < 0x21 || (unsigned char)s[i] > 0x7E)
            return 0;
    return 1;
}

/* A file of the interface as docs/interface.md has it ("Files"): valid UTF-8 and JSON, no NUL (as a
 * byte or an escape) anywhere, no key twice in any object. 0; 1 with *why (malformed: the note is
 * rejected); AFV_E_OOM. */
typedef struct {
    uint64_t h;
    const char *s;
    size_t n;
} KeyRec;

static uint64_t key_fnv(const char *s, size_t n)
{
    uint64_t h = 1469598103934665603ULL;
    for (size_t i = 0; i < n; i++)
        h = (h ^ (unsigned char)s[i]) * 1099511628211ULL;
    return h;
}

static int file_check(AfvArena *a, const char *json, size_t n, const char **why)
{
    /* the keys are counted first, then each one is looked up in a hash table of (object, key): linear
     * in the file's size, not quadratic in an object's keys (audit-afv-deep N4) */
    size_t mark = afv_arena_mark(a), nk = 0, used = 0, count = 0, cap = 16;
    char *str = (char *)afv_arena_alloc(a, n + 64), *copy;
    uint32_t oid_stack[AFV_JP_DEPTH + 2], next_oid = 0;
    int depth = 0, is_obj[AFV_JP_DEPTH + 2];
    struct Slot {
        uint64_t h;
        uint32_t oid, idx; /* idx: keys[idx - 1]; 0: free */
    } *slots;
    KeyRec *keys;
    AfvJpTok t;
    AfvJp p;
    *why = NULL;
    if (!str) {
        afv_arena_release(a, mark);
        return AFV_E_OOM;
    }
    if (!afv_utf8_valid(json, n)) {
        *why = "the file is not valid UTF-8";
        goto out;
    }
    afv_jp_init_mem(&p, json, n, str, n + 64);
    while ((t = afv_jp_next(&p)) != AFV_JP_EOF && t != AFV_JP_ERROR)
        count += t == AFV_JP_KEY;
    while (cap < 2 * count + 2)
        cap *= 2;
    copy = (char *)afv_arena_alloc(a, n + 1);
    keys = (KeyRec *)afv_arena_alloc(a, sizeof(KeyRec) * (count + 1));
    slots = (struct Slot *)afv_arena_alloc(a, sizeof(struct Slot) * cap);
    if (!copy || !keys || !slots) {
        afv_arena_release(a, mark);
        return AFV_E_OOM;
    }
    memset(slots, 0, sizeof(struct Slot) * cap);
    afv_jp_init_mem(&p, json, n, str, n + 64);
    while ((t = afv_jp_next(&p)) != AFV_JP_EOF) {
        if (t == AFV_JP_ERROR) {
            *why = p.err == AFV_E_TOO_LARGE ? "the file is nested too deeply" : "the file is not valid JSON";
            break;
        }
        if ((t == AFV_JP_STR || t == AFV_JP_KEY) && has_nul(&p)) {
            *why = "a string in the file holds a NUL character";
            break;
        }
        if ((t == AFV_JP_OBJ || t == AFV_JP_ARR) && depth <= AFV_JP_DEPTH) {
            oid_stack[depth] = t == AFV_JP_OBJ ? ++next_oid : 0;
            is_obj[depth++] = t == AFV_JP_OBJ;
        } else if ((t == AFV_JP_OBJ_END || t == AFV_JP_ARR_END) && depth > 0) {
            depth--;
        } else if (t == AFV_JP_KEY && depth > 0 && is_obj[depth - 1] && nk < count) {
            uint64_t h = key_fnv(p.str, p.str_len);
            uint32_t oid = oid_stack[depth - 1];
            size_t at = (size_t)((h ^ ((uint64_t)oid * 0x9E3779B97F4A7C15ULL)) & (cap - 1));
            while (slots[at].idx) {
                const KeyRec *k = &keys[slots[at].idx - 1];
                if (slots[at].oid == oid && slots[at].h == h && k->n == p.str_len && !memcmp(k->s, p.str, p.str_len)) {
                    *why = "an object in the file has a key twice";
                    goto out;
                }
                at = (at + 1) & (cap - 1);
            }
            memcpy(copy + used, p.str, p.str_len);
            keys[nk].s = copy + used;
            keys[nk].n = p.str_len;
            keys[nk].h = h;
            slots[at].h = h;
            slots[at].oid = oid;
            slots[at].idx = (uint32_t)++nk;
            used += p.str_len;
        }
    }
out:
    afv_arena_release(a, mark);
    return *why ? 1 : 0;
}

/* The file's top-level "v", read before anything else (a later version may look different): 0
 * when there is none or the file is not a JSON object. */
static int64_t top_v(const char *json, size_t n, char *str, size_t cap)
{
    AfvJp p;
    int64_t v = 0;
    afv_jp_init_mem(&p, json, n, str, cap);
    if (afv_jp_next(&p) != AFV_JP_OBJ)
        return 0;
    for (;;) {
        if (afv_jp_next(&p) != AFV_JP_KEY)
            return v;
        if (afv_jp_str_is(&p, "v")) {
            if (afv_jp_next(&p) != AFV_JP_NUM || afv_jp_int(&p, &v))
                return 0;
        } else if (afv_jp_skip(&p)) {
            return v;
        }
    }
}

/* The note's file into nt (its strings in a). 0 (nt->status S_REJECTED with a message when the
 * file is not a valid note), or AFV_E_OOM. */
static int parse(AfvArena *a, Note *nt, const char *json, size_t n)
{
    AfvJp p;
    char *str = (char *)afv_arena_alloc(a, n + 64);
    int v = 0, seen_id = 0, seen_created = 0, rc = 0, n_tags = 0, seen_dup = 0;
    if (!str)
        return AFV_E_OOM;
    {
        /* the malformed rules hold for every version (docs/interface.md), so they come before "v":
         * size, UTF-8, depth, a NUL, a key twice, a lone surrogate (audit F6) */
        const char *why;
        int fc = file_check(a, json, n, &why);
        if (fc < 0)
            return fc;
        if (fc) {
            nt->status = S_REJECTED;
            nt->message = why;
            return 0;
        }
    }
    if (top_v(json, n, str, n + 64) >= 2) {
        nt->unknown_v = 1;
        return 0;
    }
    afv_jp_init_mem(&p, json, n, str, n + 64);
    if (!afv_utf8_valid(json, n) || afv_jp_next(&p) != AFV_JP_OBJ)
        goto bad;
    for (;;) {
        AfvJpTok t = afv_jp_next(&p);
        if (t == AFV_JP_OBJ_END)
            break;
        if (t != AFV_JP_KEY)
            goto bad;
        if (afv_jp_str_is(&p, "v")) {
            int64_t x;
            if (afv_jp_next(&p) != AFV_JP_NUM || afv_jp_int(&p, &x) || x < 1 || x > 1000000)
                goto bad;
            v = (int)x;
        } else if (afv_jp_str_is(&p, "id")) {
            if (afv_jp_next(&p) != AFV_JP_STR || p.str_len != strlen(nt->id) || strcmp(p.str, nt->id))
                goto bad_id;
            seen_id = 1;
        } else if (afv_jp_str_is(&p, "guid")) {
            if (afv_jp_next(&p) != AFV_JP_STR || !p.str_len || p.str_len > 32 || !printable_ascii(p.str, p.str_len))
                goto bad;
            memcpy(nt->guid, p.str, p.str_len + 1);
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
                    if (afv_jp_next(&p) != AFV_JP_STR || !p.str_len || p.str_len > 255 || !(nt->nt_name = dup_str(a, &p)))
                        goto bad;
                } else if (afv_jp_str_is(&p, "id")) {
                    if (afv_jp_next(&p) != AFV_JP_NUM || afv_jp_int(&p, &nt->nt_id) || nt->nt_id <= 0)
                        goto bad;
                } else if (afv_jp_str_is(&p, "definition")) {
                    if (afv_jp_next(&p) != AFV_JP_STR)
                        goto bad;
                    if (!afv_name_notetype_file(p.str, p.str_len)) {
                        const char *why = afv_name_media_why(p.str, p.str_len);
                        nt->status = S_REJECTED;
                        nt->message = why ? why : "a note type file name does not end in .json";
                        return 0;
                    }
                    if (!(nt->definition = dup_str(a, &p)))
                        goto oom;
                } else if (afv_jp_skip(&p)) {
                    goto bad;
                }
            }
        } else if (afv_jp_str_is(&p, "deck")) {
            if (afv_jp_next(&p) != AFV_JP_STR || !p.str_len || p.str_len > 1024 || !(nt->deck = dup_str(a, &p)))
                goto bad;
        } else if (afv_jp_str_is(&p, "fields")) {
            if (afv_jp_next(&p) != AFV_JP_OBJ)
                goto bad;
            for (;;) {
                t = afv_jp_next(&p);
                if (t == AFV_JP_OBJ_END)
                    break;
                if (t != AFV_JP_KEY || nt->n_fields >= AFV_FIELDS_MAX)
                    goto bad;
                for (int i = 0; i < nt->n_fields; i++)
                    if (!strcmp(nt->fname[i], p.str))
                        goto bad; /* (a field given twice) */
                if (!(nt->fname[nt->n_fields] = dup_str(a, &p)) || afv_jp_next(&p) != AFV_JP_STR ||
                    !(nt->fvalue[nt->n_fields] = dup_str(a, &p)))
                    goto bad;
                nt->n_fields++;
            }
        } else if (afv_jp_str_is(&p, "tags")) {
            AfvArenaSink tags;
            int more;
            if (afv_jp_next(&p) != AFV_JP_ARR)
                goto bad;
            afv_arena_sink_init(&tags, a, AFV_INBOX_JSON_MAX);
            while ((more = afv_jp_array_next(&p)) == 1) {
                if (++n_tags > AFV_INBOX_TAGS_MAX || afv_jp_next(&p) != AFV_JP_STR || has_nul(&p) || !tag_ok(p.str, p.str_len))
                    goto bad_tag;
                if (tags.len)
                    afv_sink_put(&tags.sink, " ", 1);
                afv_sink_put(&tags.sink, p.str, p.str_len);
            }
            afv_sink_put(&tags.sink, "", 1);
            if (more < 0 || tags.sink.err)
                goto bad;
            nt->tags = (const char *)tags.data;
        } else if (afv_jp_str_is(&p, "media")) {
            int more;
            if (afv_jp_next(&p) != AFV_JP_ARR)
                goto bad;
            while ((more = afv_jp_array_next(&p)) == 1) {
                if (afv_jp_next(&p) != AFV_JP_STR || nt->n_media >= AFV_INBOX_MEDIA_PER_NOTE)
                    goto bad;
                if ((nt->message = afv_name_media_why(p.str, p.str_len)) != NULL) {
                    nt->status = S_REJECTED;
                    return 0;
                }
                if (!(nt->media[nt->n_media++] = dup_str(a, &p)))
                    goto oom;
            }
            if (more < 0)
                goto bad;
        } else if (afv_jp_str_is(&p, "created")) {
            if (afv_jp_next(&p) != AFV_JP_NUM || afv_jp_int(&p, &nt->created))
                goto bad;
            if (nt->created < AFV_INBOX_CREATED_MIN || nt->created > AFV_INBOX_CREATED_MAX) {
                nt->status = S_REJECTED;
                nt->message = "created is not between 2006-01-01 and 2100-01-01 (seconds)";
                return 0;
            }
            seen_created = 1;
        } else if (afv_jp_str_is(&p, "duplicate_check")) {
            t = afv_jp_next(&p);
            if (t == AFV_JP_NULL)
                continue;
            if (t != AFV_JP_OBJ)
                goto bad;
            for (;;) {
                int more;
                t = afv_jp_next(&p);
                if (t == AFV_JP_OBJ_END)
                    break;
                if (t != AFV_JP_KEY)
                    goto bad;
                if (!afv_jp_str_is(&p, "fields")) {
                    if (afv_jp_skip(&p))
                        goto bad;
                    continue;
                }
                seen_dup = 1;
                if (afv_jp_next(&p) != AFV_JP_ARR)
                    goto bad;
                while ((more = afv_jp_array_next(&p)) == 1)
                    if (afv_jp_next(&p) != AFV_JP_STR || nt->n_dup >= AFV_INBOX_DUP_FIELDS ||
                        !(nt->dup[nt->n_dup++] = dup_str(a, &p)))
                        goto bad;
                if (more < 0)
                    goto bad;
            }
        } else if (afv_jp_skip(&p)) { /* a key this reader does not know is ignored */
            goto bad;
        }
    }
    if (afv_jp_next(&p) != AFV_JP_EOF || v != 1 || !seen_id || !seen_created || !nt->deck ||
        (!nt->nt_name && !nt->nt_id))
        goto bad;
    if (seen_dup && nt->n_dup < 1) {
        nt->status = S_REJECTED;
        nt->message = "duplicate_check lists no field (it takes 1-4)";
        return 0;
    }
    if (!nt->tags)
        nt->tags = "";
    if (!nt->guid[0])
        afv_inbox_derive_guid(nt->client, nt->id, nt->guid);
    return rc;
bad_tag:
    nt->status = S_REJECTED;
    nt->message = "a tag is empty, over 100 bytes, or holds a space, U+3000 or a control character, or there are over 32 tags";
    return 0;
bad_id:
    nt->status = S_REJECTED;
    nt->message = "the file's id is not its file name's";
    return 0;
oom:
    return AFV_E_OOM;
bad:
    nt->status = S_REJECTED;
    nt->message = has_nul(&p) ? "a string in the file holds a NUL character" : "the file is not a valid version-1 note";
    return 0;
}

/* ---------------- results ---------------- */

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

/* A note's result: first the app's own record, private/inbox/<client>/<id>.json (what later syncs
 * decide by), then its report for the client, outbox/<client>/<id>.json (docs/interface.md: the
 * outbox is a report; a client that removes one early loses the report, not the note). Both by the
 * .old rule. */
static int write_one(const AfvInboxEnv *env, const char *top, const char *client, const char *id, const char *buf,
                     size_t len)
{
    char dir[AFV_PATH_MAX], p[AFV_PATH_MAX];
    int rc;
    if (!strncmp(top, "private/", 8) && !path(dir, sizeof(dir), "%s/private", env->root))
        env->fs->mkdir(env->fs->ud, dir);
    if ((rc = path(dir, sizeof(dir), "%s/%s", env->root, top)))
        return rc;
    env->fs->mkdir(env->fs->ud, dir);
    if ((rc = path(dir, sizeof(dir), "%s/%s/%s", env->root, top, client)) || (rc = path(p, sizeof(p), "%s/%s.json", dir, id)))
        return rc;
    env->fs->mkdir(env->fs->ud, dir);
    return afv_fs_replace(env->fs, p, buf, len);
}

static int write_result(const AfvInboxEnv *env, const char *client, const char *id, int status, int synced,
                        int64_t nid, const char *message)
{
    char buf[640];
    Fixed f;
    int rc;
    if (status == S_REJECTED)
        nid = 0; /* (docs/interface.md: 0 for rejected) */
    fixed_init(&f, buf, sizeof(buf));
    afv_sink_puts(&f.sink, "{\"v\":1,\"id\":");
    afv_sink_jstr(&f.sink, id, strlen(id));
    afv_sink_puts(&f.sink, ",\"status\":\"");
    afv_sink_puts(&f.sink, status_name[status]);
    afv_sink_puts(&f.sink, synced ? "\",\"synced\":true,\"note_id\":" : "\",\"synced\":false,\"note_id\":");
    afv_sink_i64(&f.sink, nid);
    afv_sink_puts(&f.sink, ",\"time\":");
    afv_sink_i64(&f.sink, env->now);
    afv_sink_puts(&f.sink, ",\"message\":");
    if (status == S_REJECTED && message)
        afv_sink_jstr(&f.sink, message, strlen(message));
    else
        afv_sink_puts(&f.sink, "\"\"");
    afv_sink_puts(&f.sink, "}\n");
    if (f.sink.err)
        return f.sink.err;
    if ((rc = write_one(env, AFV_PRIVATE_INBOX, client, id, buf, f.len)))
        return rc;
    /* the report: a failure there (any app can put a file where outbox/<client>/ goes) is only this
     * note's, never the sync's (audit F5): REPORT_FAILED, and the next sync writes it from the record */
    if (write_one(env, "outbox", client, id, buf, f.len)) {
        say(env, "inbox: a note's report could not be written to the outbox: the next sync writes it again");
        return REPORT_FAILED;
    }
    return 0;
}

/* The outbox report rewritten from the app's record, byte for byte: for a note whose record is final
 * while its report may not be (a stop between the two writes). 0, or < 0. */
static int report_from_record(const AfvInboxEnv *env, AfvArena *a, const char *client, const char *id)
{
    char p[AFV_PATH_MAX], *json;
    size_t mark = afv_arena_mark(a), len;
    int rc;
    if ((rc = path(p, sizeof(p), "%s/" AFV_PRIVATE_INBOX "/%s/%s.json", env->root, client, id)) ||
        (rc = afv_fs_read(env->fs, a, p, 4096, 1, &json, &len))) {
        afv_arena_release(a, mark);
        return rc > 0 ? 0 : rc;
    }
    rc = write_one(env, "outbox", client, id, json, len);
    afv_arena_release(a, mark);
    return rc;
}

/* The note's earlier result (the app's own record): its status (S_*) and whether it was synced; S_NONE when there is none. */
static int read_result(const AfvInboxEnv *env, AfvArena *a, const char *client, const char *id, int *synced,
                       int64_t *nid)
{
    char p[AFV_PATH_MAX], *json, str[64];
    size_t mark = afv_arena_mark(a), len;
    AfvJp jp;
    int status = S_NONE;
    *synced = 0;
    *nid = 0;
    if (path(p, sizeof(p), "%s/" AFV_PRIVATE_INBOX "/%s/%s.json", env->root, client, id) ||
        afv_fs_read(env->fs, a, p, 4096, 1, &json, &len))
        return S_NONE;
    afv_jp_init_mem(&jp, json, len, str, sizeof(str));
    if (afv_jp_next(&jp) == AFV_JP_OBJ)
        for (;;) {
            AfvJpTok t = afv_jp_next(&jp);
            if (t != AFV_JP_KEY)
                break;
            if (afv_jp_str_is(&jp, "status")) {
                if (afv_jp_next(&jp) != AFV_JP_STR)
                    break;
                for (int s = S_ADDED; s <= S_REJECTED; s++)
                    if (afv_jp_str_is(&jp, status_name[s]))
                        status = s;
            } else if (afv_jp_str_is(&jp, "synced")) {
                *synced = afv_jp_next(&jp) == AFV_JP_TRUE;
            } else if (afv_jp_str_is(&jp, "note_id")) {
                if (afv_jp_next(&jp) != AFV_JP_NUM || afv_jp_int(&jp, nid))
                    *nid = 0;
            } else if (afv_jp_skip(&jp)) {
                break;
            }
        }
    afv_arena_release(a, mark);
    return status;
}

/* The note's file goes once its result is final. Its media files stay: they are the client's
 * (docs/interface.md), which may name them again in a later note. */
static int remove_note(const AfvInboxEnv *env, AfvArena *a, const Note *nt)
{
    char p[AFV_PATH_MAX];
    int rc;
    (void)a;
    if ((rc = path(p, sizeof(p), "%s/inbox/%s/%s.json", env->root, nt->client, nt->id)))
        return rc;
    return env->fs->remove(env->fs->ud, p);
}

/* ---------------- a batch ---------------- */

typedef struct {
    int64_t nt_id;
    const char *name, *definition, *client; /* the key */
    AfvNotetype *nt;                        /* NULL: not found (and no definition) */
    int rc;
} NtCache;

typedef struct {
    const AfvInboxEnv *env;
    AfvArena *a;
    Note *notes;
    int n;
    NtCache cache[16];
    int n_cache;
    AfvInboxCounts *k;
    int rc;
    const char *client;
    const char *adding;    /* the client's journal of an earlier run: ids joined by \n, or NULL */
    int64_t adding_ms;     /* when that journal was written (ms), 0 unknown */
} Batch;

/* A client's note type definition, checked before rslib sees it, so that a note type the app
 * cannot use is never added to the collection: a JSON object with a "name", 1-64 "flds" with
 * distinct names, and at least one of "tmpls". 0; AFV_E_PARSE or AFV_E_TOO_LARGE (each rejects the
 * note); AFV_E_OOM. rslib then gives it a free id if its own is taken, and marks it for the sync
 * (usn -1, mod now: docs/engine.md). */
static int check_definition(AfvArena *a, const char *json, size_t n, const Note *nt, const char **why)
{
    size_t mark = afv_arena_mark(a);
    char *str = (char *)afv_arena_alloc(a, n + 64);
    const char *names[AFV_FIELDS_MAX];
    int n_f = 0, n_t = 0, has_name = 0, more, rc = AFV_E_PARSE;
    AfvJpTok t;
    AfvJp p;
    if (!str)
        return AFV_E_OOM;
    *why = NULL;
    {
        int fc = file_check(a, json, n, why);
        if (fc) {
            afv_arena_release(a, mark);
            return fc < 0 ? fc : AFV_E_PARSE;
        }
    }
    afv_jp_init_mem(&p, json, n, str, n + 64);
    if (afv_jp_next(&p) != AFV_JP_OBJ)
        goto out;
    while ((t = afv_jp_next(&p)) != AFV_JP_OBJ_END) {
        if (t != AFV_JP_KEY)
            goto out;
        if (afv_jp_str_is(&p, "name")) {
            if (afv_jp_next(&p) != AFV_JP_STR || !p.str_len || has_nul(&p))
                goto out;
            if ((*why = afv_name_notetype_why(p.str, p.str_len)) != NULL)
                goto out;
            if (nt->nt_name && strcmp(p.str, nt->nt_name)) {
                *why = "the note type definition's name is not the note's note type name";
                goto out;
            }
            has_name = 1;
        } else if (afv_jp_str_is(&p, "id") && nt->nt_id) {
            int64_t id = 0;
            if (afv_jp_next(&p) != AFV_JP_NUM || afv_jp_int(&p, &id) || id != nt->nt_id) {
                *why = "the note type definition's id is not the note's note type id";
                goto out;
            }
        } else if (afv_jp_str_is(&p, "type")) {
            int64_t type = -1;
            if (afv_jp_next(&p) != AFV_JP_NUM || afv_jp_int(&p, &type) || type != 0) {
                *why = "the note type definition is not a standard one (\"type\": 0); cloze note types are not taken";
                goto out;
            }
        } else if (afv_jp_str_is(&p, "flds")) {
            if (afv_jp_next(&p) != AFV_JP_ARR)
                goto out;
            while ((more = afv_jp_array_next(&p)) == 1) {
                if (afv_jp_next(&p) != AFV_JP_OBJ)
                    goto out;
                if (n_f >= AFV_FIELDS_MAX) {
                    rc = AFV_E_TOO_LARGE;
                    *why = "the note type definition has over 64 fields";
                    goto out;
                }
                names[n_f] = NULL;
                while ((t = afv_jp_next(&p)) != AFV_JP_OBJ_END) {
                    if (t != AFV_JP_KEY)
                        goto out;
                    if (afv_jp_str_is(&p, "name")) {
                        if (afv_jp_next(&p) != AFV_JP_STR || !p.str_len)
                            goto out;
                        if ((*why = afv_name_field_why(p.str, p.str_len)) != NULL)
                            goto out;
                        if (!(names[n_f] = dup_str(a, &p))) {
                            rc = has_nul(&p) ? AFV_E_PARSE : AFV_E_OOM;
                            goto out;
                        }
                    } else if (afv_jp_skip(&p)) {
                        goto out;
                    }
                }
                if (!names[n_f])
                    goto out;
                for (int i = 0; i < n_f; i++)
                    if (afv_name_fold_eq(names[i], names[n_f])) { /* (rslib's UniCase: full case folding) */
                        *why = "the note type definition has two fields of one name (letter case aside)";
                        goto out;
                    }
                n_f++;
            }
            if (more < 0)
                goto out;
        } else if (afv_jp_str_is(&p, "tmpls")) {
            if (afv_jp_next(&p) != AFV_JP_ARR)
                goto out;
            while ((more = afv_jp_array_next(&p)) == 1) {
                if (afv_jp_skip(&p))
                    goto out;
                if (++n_t > AFV_INBOX_TEMPLATES_MAX) {
                    *why = "the note type definition has over 32 templates";
                    goto out;
                }
            }
            if (more < 0)
                goto out;
        } else if (afv_jp_skip(&p)) {
            goto out;
        }
    }
    if (afv_jp_next(&p) == AFV_JP_EOF && has_name && n_f >= 1 && n_t >= 1)
        rc = 0;
    else if (!*why)
        *why = "the note type definition needs a name, 1-64 fields with unique non-empty names and 1-32 templates";
out:
    if (rc == AFV_E_PARSE && p.err == AFV_E_TOO_LARGE)
        rc = AFV_E_TOO_LARGE;
    afv_arena_release(a, mark);
    return rc;
}

static int resolve_notetype(Batch *b, Note *nt)
{
    const AfvStore *st = b->env->store;
    AfvNotetype *out;
    int rc;
    for (int i = 0; i < b->n_cache; i++) {
        NtCache *c = &b->cache[i];
        if (c->nt_id == nt->nt_id && !strcmp(c->client, nt->client) &&
            !strcmp(c->name ? c->name : "", nt->nt_name ? nt->nt_name : "") &&
            !strcmp(c->definition ? c->definition : "", nt->definition ? nt->definition : "")) {
            nt->nt = c->nt;
            return c->rc;
        }
    }
    if (!(out = (AfvNotetype *)afv_arena_alloc(b->a, sizeof(*out))))
        return AFV_E_OOM;
    rc = AFV_STORE_NONE;
    if (nt->nt_id) /* by id first */
        rc = st->notetype_find(st->ud, nt->nt_id, NULL, out);
    if (rc == AFV_STORE_NONE && nt->nt_name)
        rc = st->notetype_find(st->ud, 0, nt->nt_name, out);
    if (rc == AFV_STORE_NONE && nt->definition) { /* neither: the client's definition, a new one */
        char p[AFV_PATH_MAX], *json;
        size_t mark = afv_arena_mark(b->a), len;
        if ((rc = path(p, sizeof(p), "%s/inbox/%s/notetypes/%s", b->env->root, nt->client, nt->definition)) == 0) {
            rc = afv_fs_read(b->env->fs, b->a, p, AFV_INBOX_NOTETYPE_MAX, 0, &json, &len);
            if (rc == 0) {
                if (!(rc = check_definition(b->a, json, len, nt, &nt->nt_why)))
                    rc = st->notetype_add(st->ud, json, len, out);
                if (rc == 0)
                    say(b->env, "inbox: a client's note type definition added as a new note type");
            } else if (rc > 0 || rc == AFV_E_TOO_LARGE) {
                rc = AFV_E_PARSE;
            }
        }
        afv_arena_release(b->a, mark);
    }
    if (b->n_cache < (int)(sizeof(b->cache) / sizeof(b->cache[0]))) {
        NtCache *c = &b->cache[b->n_cache++];
        c->nt_id = nt->nt_id;
        c->name = nt->nt_name;
        c->definition = nt->definition;
        c->client = nt->client;
        c->nt = rc ? NULL : out;
        c->rc = rc;
    }
    nt->nt = rc ? NULL : out;
    return rc;
}

/* ---- the duplicate check: the batch's keys, then one walk of each note type's notes ---- */

static uint64_t fnv(uint64_t h, const void *p, size_t n)
{
    const uint8_t *b = (const uint8_t *)p;
    for (size_t i = 0; i < n; i++)
        h = (h ^ b[i]) * 1099511628211ull;
    return h;
}

static uint64_t key_hash(int64_t ntid, char *const *norm, const size_t *len, int n)
{
    uint64_t h = fnv(1469598103934665603ull, &ntid, sizeof(ntid));
    for (int i = 0; i < n; i++) {
        h = fnv(h, norm[i], len[i]);
        h = fnv(h, "\x1f", 1);
    }
    return h;
}

/* field i of the inbox's listed ones: reading normalisation for the second (as the index pairs
 * its key and reading: docs/duplicate-index.md) */
static int reading_flag(int i)
{
    return i == 1;
}

typedef struct {
    Batch *b;
    int64_t ntid;
    const int *idx;
    int n_idx;
    int *members; /* the batch's notes of this group, by key hash */
    int n_members;
    char *scratch;
} Walk;

static int walk_note(void *ctx, int64_t nid, const char *guid, const char *flds, size_t len)
{
    Walk *w = (Walk *)ctx;
    const char *f[AFV_FIELDS_MAX];
    size_t fl[AFV_FIELDS_MAX], used = 0;
    char *norm[AFV_INBOX_DUP_FIELDS];
    size_t nlen[AFV_INBOX_DUP_FIELDS];
    int nf = 0;
    const char *start = flds;
    uint64_t h;
    for (size_t i = 0; i <= len && nf < AFV_FIELDS_MAX; i++)
        if (i == len || flds[i] == 0x1F) {
            f[nf] = start;
            fl[nf++] = (size_t)(flds + i - start);
            start = flds + i + 1;
        }
    for (int k = 0; k < w->n_idx; k++) {
        size_t n;
        if (w->idx[k] >= nf || (n = fl[w->idx[k]]) > AFV_INDEX_FIELD_MAX)
            return 0; /* (a field over the index's limit never matches) */
        norm[k] = w->scratch + used;
        memcpy(norm[k], f[w->idx[k]], n);
        nlen[k] = afv_index_normalize(norm[k], n, reading_flag(k));
        used += n + 1;
    }
    h = key_hash(w->ntid, norm, nlen, w->n_idx);
    for (int m = 0; m < w->n_members; m++) {
        Note *nt = &w->b->notes[w->members[m]];
        int same = nt->dup_hash == h;
        for (int k = 0; same && k < w->n_idx; k++)
            same = nt->dup_len[k] == nlen[k] && !memcmp(nt->dup_norm[k], norm[k], nlen[k]);
        if (!same)
            continue;
        if (!strcmp(guid, nt->guid))
            nt->same_guid = 1; /* the note itself, added before: not a duplicate */
        else if (!nt->dup_nid)
            nt->dup_nid = nid;
    }
    return 0;
}

/* The GUID check comes first (docs/interface.md: GUID -> exists, then duplicate_check): one walk of
 * the collection's notes marks the batch's duplicate-checked notes whose GUID is there already, so
 * duplicate_pass skips them (audit F4). Only for a batch with a duplicate_check: otherwise the add's
 * own GUID check says exists. */
static uint32_t guid_hash32(const char *g)
{
    uint32_t h = 2166136261u;
    for (; *g; g++)
        h = (h ^ (unsigned char)*g) * 16777619u;
    return h;
}

static int guid_note(void *ctx, int64_t nid, const char *guid, const char *flds, size_t len)
{
    Batch *b = (Batch *)ctx;
    uint32_t h = guid_hash32(guid);
    (void)nid, (void)flds, (void)len;
    for (int i = 0; i < b->n; i++) {
        Note *nt = &b->notes[i];
        if (!nt->status && nt->n_dup && nt->guid_hash == h && !strcmp(nt->guid, guid))
            nt->guid_present = 1;
    }
    return 0;
}

static int guid_pass(Batch *b)
{
    int any = 0;
    for (int i = 0; i < b->n; i++) {
        Note *nt = &b->notes[i];
        if (!nt->status && nt->n_dup) {
            nt->guid_hash = guid_hash32(nt->guid);
            any = 1;
        }
    }
    return any ? b->env->store->notes_foreach(b->env->store->ud, 0, guid_note, b) : 0;
}

static int duplicate_pass(Batch *b)
{
    size_t mark = afv_arena_mark(b->a);
    int done[AFV_INBOX_BATCH];
    char *scratch = (char *)afv_arena_alloc(b->a, AFV_INBOX_DUP_FIELDS * (AFV_INDEX_FIELD_MAX + 1));
    int *members = (int *)afv_arena_alloc(b->a, sizeof(int) * (size_t)b->n);
    int rc = 0;
    if (!scratch || !members)
        return AFV_E_OOM;
    memset(done, 0, sizeof(done));
    for (int i = 0; i < b->n && !rc; i++) {
        Note *g = &b->notes[i];
        Walk w;
        if (done[i] || g->status || !g->n_dup || !g->dup_ok || g->guid_present)
            continue;
        /* the group: the notes of this note type checking these fields */
        w.b = b;
        w.ntid = g->nt->id;
        w.idx = g->dup_idx;
        w.n_idx = g->n_dup;
        w.members = members;
        w.n_members = 0;
        w.scratch = scratch;
        for (int j = i; j < b->n; j++) {
            Note *o = &b->notes[j];
            if (done[j] || o->status || !o->n_dup || !o->dup_ok || o->guid_present || o->nt->id != g->nt->id ||
                o->n_dup != g->n_dup ||
                memcmp(o->dup_idx, g->dup_idx, sizeof(int) * (size_t)g->n_dup))
                continue;
            done[j] = 1;
            members[w.n_members++] = j;
        }
        rc = b->env->store->notes_foreach(b->env->store->ud, w.ntid, walk_note, &w);
        for (int m = 0; m < w.n_members && !rc; m++) {
            Note *x = &b->notes[members[m]];
            if (!x->same_guid && x->dup_nid) { /* (the note itself in the collection: its GUID decides) */
                x->status = S_DUPLICATE;
                x->nid = x->dup_nid;
            }
        }
        /* within the batch: a later note with the same keys duplicates an earlier one */
        for (int m = 0; m < w.n_members && !rc; m++)
            for (int q = 0; q < m; q++) {
                Note *x = &b->notes[members[q]], *y = &b->notes[members[m]];
                int same = x->dup_hash == y->dup_hash && !y->status && strcmp(x->guid, y->guid);
                for (int k = 0; same && k < y->n_dup; k++)
                    same = x->dup_len[k] == y->dup_len[k] && !memcmp(x->dup_norm[k], y->dup_norm[k], y->dup_len[k]);
                if (same && y->dup_of < 0)
                    y->dup_of = members[q];
            }
    }
    afv_arena_release(b->a, mark);
    return rc;
}

/* A media file read whole (at most AFV_INBOX_MEDIA_MAX): 0, 1 (absent or too large), or < 0. */
static int read_media(Batch *b, const Note *nt, const char *name, char **data, size_t *len)
{
    char p[AFV_PATH_MAX];
    int rc;
    if ((rc = path(p, sizeof(p), "%s/inbox/%s/media/%s", b->env->root, nt->client, name)))
        return 1;
    rc = afv_fs_read(b->env->fs, b->a, p, AFV_INBOX_MEDIA_MAX, 0, data, len);
    if (rc == AFV_FS_ABSENT || rc == AFV_E_TOO_LARGE || (!rc && !*len))
        return 1;
    return rc;
}

/* ---------------- the journal of the notes being added ---------------- */

/* Before a batch's adds, private/inbox/<client>/.adding.json lists their ids; it goes after their
 * records are written. A run that stopped between an add and its record leaves the journal: the next
 * run knows those notes may be in the collection by its own add (docs/interface.md: a note this app
 * added keeps the result added). ".adding" is no note's id (ids have no dot). */
static int journal_write(const Batch *b)
{
    size_t mark = afv_arena_mark(b->a), cap = 64u + (size_t)b->n * (AFV_ID_MAX + 4u);
    char *buf = (char *)afv_arena_alloc(b->a, cap);
    Fixed f;
    int rc, any = 0;
    if (!buf)
        return AFV_E_OOM;
    fixed_init(&f, buf, cap);
    afv_sink_puts(&f.sink, "{\"v\":1,\"time_ms\":");
    afv_sink_i64(&f.sink, (b->env->now - 1) * 1000); /* (a note added after it has an id at least this) */
    afv_sink_puts(&f.sink, ",\"ids\":[");
    for (int i = 0; i < b->n; i++) {
        const Note *nt = &b->notes[i];
        if (nt->status || nt->dup_of >= 0)
            continue;
        if (any++)
            afv_sink_puts(&f.sink, ",");
        afv_sink_jstr(&f.sink, nt->id, strlen(nt->id));
    }
    afv_sink_puts(&f.sink, "]}\n");
    rc = f.sink.err ? f.sink.err : any ? write_one(b->env, AFV_PRIVATE_INBOX, b->client, ".adding", buf, f.len) : 0;
    afv_arena_release(b->a, mark);
    return rc;
}

static void journal_remove(const Batch *b)
{
    char p[AFV_PATH_MAX];
    if (!path(p, sizeof(p), "%s/" AFV_PRIVATE_INBOX "/%s/.adding.json", b->env->root, b->client))
        afv_fs_remove_all(b->env->fs, p);
}

/* The client's journal, if an earlier run left one: its ids joined by \n (in the arena), or NULL. */
static const char *journal_read(const AfvInboxEnv *env, AfvArena *a, const char *client, int64_t *time_ms)
{
    char p[AFV_PATH_MAX], *json, *out, *str;
    size_t len, at = 0;
    AfvJp jp;
    int more;
    if (path(p, sizeof(p), "%s/" AFV_PRIVATE_INBOX "/%s/.adding.json", env->root, client) ||
        afv_fs_read(env->fs, a, p, AFV_INBOX_JSON_MAX, 1, &json, &len) || !(out = (char *)afv_arena_alloc(a, len + 2)) ||
        !(str = (char *)afv_arena_alloc(a, len + 64)))
        return NULL;
    out[0] = '\n';
    at = 1;
    afv_jp_init_mem(&jp, json, len, str, len + 64);
    if (afv_jp_next(&jp) != AFV_JP_OBJ)
        return NULL;
    *time_ms = 0;
    while (afv_jp_next(&jp) == AFV_JP_KEY) {
        if (afv_jp_str_is(&jp, "time_ms")) {
            if (afv_jp_next(&jp) != AFV_JP_NUM || afv_jp_int(&jp, time_ms))
                *time_ms = 0;
            continue;
        }
        if (!afv_jp_str_is(&jp, "ids")) {
            if (afv_jp_skip(&jp))
                return NULL;
            continue;
        }
        if (afv_jp_next(&jp) != AFV_JP_ARR)
            return NULL;
        while ((more = afv_jp_array_next(&jp)) == 1) {
            if (afv_jp_next(&jp) != AFV_JP_STR || !afv_name_id(jp.str, jp.str_len) || at + jp.str_len + 2 > len + 2)
                return NULL;
            memcpy(out + at, jp.str, jp.str_len);
            at += jp.str_len;
            out[at++] = '\n';
        }
        if (more < 0)
            return NULL;
    }
    out[at] = '\0';
    return out;
}

static int journal_has(const char *journal, const char *id)
{
    size_t n = strlen(id);
    for (const char *p = journal; p && (p = strstr(p, id)) != NULL; p += n)
        if (p[-1] == '\n' && p[n] == '\n')
            return 1;
    return 0;
}

/* The note this app added for this id before it stopped. The bridge gives a note added with
 * "created" the first free id from created * 1000 on, but in a transaction after the add's own
 * (afv_rslib.h: rsl_note.created), so a stop between the two leaves the add's time as its id: at or
 * after the journal's time. A note the collection had before has neither. */
static int ours(const Note *nt, int64_t journal_ms)
{
    return (nt->nid >= nt->created * 1000 && nt->nid < nt->created * 1000 + 1000) ||
           (journal_ms > 0 && nt->nid >= journal_ms);
}

static int process(Batch *b)
{
    const AfvStore *st = b->env->store;
    int rc = 0;
    /* 1. note types, fields, media's names and bytes, the duplicate keys */
    for (int i = 0; i < b->n && !rc; i++) {
        Note *nt = &b->notes[i];
        nt->dup_of = -1;
        if (nt->status)
            continue;
        if ((rc = resolve_notetype(b, nt))) {
            if (rc < 0 && rc != AFV_E_PARSE && rc != AFV_E_TOO_LARGE)
                return rc;
            nt->status = S_REJECTED;
            nt->message = nt->nt_why ? nt->nt_why
                          : rc == AFV_E_PARSE     ? "the note type definition is not one Anki accepts"
                          : rc == AFV_E_TOO_LARGE ? "the note type is too large for the app (over 64 fields, or nested too deeply)"
                                                  : "the note type is not in the collection, and no definition came with it";
            rc = 0;
            continue;
        }
        for (int f = 0; f < nt->nt->n_fields; f++)
            nt->ordered[f] = "";
        for (int k = 0; k < nt->n_fields && !nt->status; k++) {
            int found = 0;
            for (int f = 0; f < nt->nt->n_fields && !found; f++)
                if (!strcmp(nt->nt->field[f], nt->fname[k])) {
                    nt->ordered[f] = nt->fvalue[k];
                    found = 1;
                }
            if (!found) {
                nt->status = S_REJECTED;
                nt->message = "a field name is not the note type's";
            }
        }
        for (int k = 0; k < nt->n_dup && !nt->status; k++) {
            int found = -1;
            for (int f = 0; f < nt->nt->n_fields; f++)
                if (!strcmp(nt->nt->field[f], nt->dup[k]))
                    found = f;
            if (found < 0) {
                nt->status = S_REJECTED;
                nt->message = "a duplicate_check field is not the note type's";
            }
            nt->dup_idx[k] = found;
        }
        if (nt->status)
            continue;
        for (int k = 0; k < nt->n_dup && !nt->status; k++)
            if (afv_name_nfc_suspect(nt->ordered[nt->dup_idx[k]], strlen(nt->ordered[nt->dup_idx[k]]))) {
                /* rslib stores the note in NFC: a field that is not would never equal the stored text,
                 * so the duplicate check could not work (audit-afv-engine F3) */
                nt->status = S_REJECTED;
                nt->message = "a duplicate_check field is not in NFC (Anki's normal form): normalise it first";
            }
        if (nt->status)
            continue;
        nt->dup_ok = 1;
        for (int k = 0; k < nt->n_dup; k++) {
            size_t n = strlen(nt->ordered[nt->dup_idx[k]]);
            if (n > AFV_INDEX_FIELD_MAX) {
                nt->dup_ok = 0; /* (over the index's limit: it never matches) */
                break;
            }
            if (!(nt->dup_norm[k] = afv_arena_strndup(b->a, nt->ordered[nt->dup_idx[k]], n)))
                return AFV_E_OOM;
            nt->dup_len[k] = afv_index_normalize(nt->dup_norm[k], n, reading_flag(k));
            if (k == 0 && !nt->dup_len[0]) {
                nt->dup_ok = 0; /* (an empty key compares nothing: docs/interface.md, E1) */
                break;
            }
        }
        if (nt->n_dup && nt->dup_ok)
            nt->dup_hash = key_hash(nt->nt->id, nt->dup_norm, nt->dup_len, nt->n_dup);
        for (int m = 0; m < nt->n_media && !nt->status; m++) {
            size_t mark = afv_arena_mark(b->a), len;
            char *data;
            int status = 0;
            rc = read_media(b, nt, nt->media[m], &data, &len);
            if (rc == 1) {
                nt->status = S_REJECTED;
                nt->message = "a media file is missing, empty or over 8 MiB";
                rc = 0;
            } else if (!rc && !(rc = st->media_status(st->ud, nt->media[m], data, len, &status)) &&
                       status == AFV_MEDIA_DIFFERENT) {
                if (nt->recovering || (st->media_registered && st->media_registered(st->ud, nt->media[m]) == 0)) {
                    /* the note of an add that stopped (its journal names it), or a file the media
                     * database has no entry for (an earlier build's stopped add): the half copy that
                     * add left, not another program's, so it is replaced (B1) */
                    nt->media_replace |= 1u << m;
                } else {
                    nt->status = S_REJECTED;
                    nt->message = "a media file of that name, with other bytes, is in the collection";
                }
            }
            afv_arena_release(b->a, mark);
        }
    }
    /* 2. the GUID check, then the duplicate check */
    if (!rc)
        rc = guid_pass(b);
    if (!rc)
        rc = duplicate_pass(b);
    /* 3. media, then the notes, the journal first */
    if (!rc)
        rc = journal_write(b);
    for (int i = 0; i < b->n && !rc; i++) {
        Note *nt = &b->notes[i];
        AfvStoreNote sn;
        int existed = 0;
        if (nt->status)
            continue;
        if (nt->dup_of >= 0 && !nt->same_guid) {
            Note *first = &b->notes[nt->dup_of];
            if (first->status == S_ADDED || first->status == S_EXISTS) {
                nt->status = S_DUPLICATE;
                nt->nid = first->nid;
                continue;
            }
        }
        for (int m = 0; m < nt->n_media && !rc; m++) {
            size_t mark = afv_arena_mark(b->a), len;
            char *data;
            int status = 0;
            rc = read_media(b, nt, nt->media[m], &data, &len);
            if (rc == 1) {
                rc = 0;
                nt->status = S_REJECTED;
                nt->message = "a media file is missing, empty or over 8 MiB";
            } else if (!rc && !(rc = st->media_status(st->ud, nt->media[m], data, len, &status))) {
                if (status == AFV_MEDIA_DIFFERENT && (nt->media_replace & (1u << m)) &&
                    !(rc = st->remove_media(st->ud, nt->media[m]))) {
                    say(b->env, "inbox: a media file an earlier add left half-copied is replaced");
                    status = AFV_MEDIA_ABSENT;
                }
                if (!rc && status == AFV_MEDIA_ABSENT)
                    rc = st->add_media(st->ud, nt->media[m], data, len);
            }
            afv_arena_release(b->a, mark);
        }
        if (rc || nt->status)
            continue;
        memset(&sn, 0, sizeof(sn));
        sn.notetype_id = nt->nt->id;
        sn.deck = nt->deck;
        sn.fields = nt->ordered;
        sn.n_fields = nt->nt->n_fields;
        sn.guid = nt->guid;
        sn.tags = nt->tags;
        sn.created = nt->created;
        if ((rc = st->add_note(st->ud, &sn, &nt->nid, &existed)) == AFV_E_PARSE) {
            /* Anki refused this note (its deck is a filtered deck, or a name Anki does not take):
             * the note's rejection, never the sync's (docs/interface.md) */
            nt->status = S_REJECTED;
            nt->message = "Anki refused the note: its deck is a filtered deck, or a name in it is one Anki does not take";
            nt->nid = 0;
            rc = 0;
            continue;
        }
        if (rc)
            break;
        /* added before but never synced, or added by a run that stopped before its record: still
         * "added" (docs/interface.md) */
        nt->status = existed && !nt->prev_added && !(nt->recovering && ours(nt, b->adding_ms)) ? S_EXISTS : S_ADDED;
        if (!existed)
            b->k->inserted++;
        /* its result at once, so that an interruption between an add and its result is one note
         * wide (that note is then reported "exists" by the next run: docs/engine.md) */
        if ((rc = write_result(b->env, nt->client, nt->id, nt->status, 0, nt->nid, nt->message)) < 0)
            break;
        nt->report_failed = rc == REPORT_FAILED;
        rc = 0;
        nt->written = 1;
    }
    /* 4. the results */
    for (int i = 0; i < b->n; i++) {
        Note *nt = &b->notes[i];
        int wrc;
        if (!nt->status)
            continue;
        if (!nt->written && (wrc = write_result(b->env, nt->client, nt->id, nt->status, 0, nt->nid, nt->message))) {
            if (wrc < 0) {
                if (!rc)
                    rc = wrc;
                continue;
            }
            nt->report_failed = 1;
        }
        switch (nt->status) {
        case S_ADDED: b->k->added++; b->k->pending++; break;
        case S_EXISTS: b->k->exists++; b->k->pending++; break;
        case S_DUPLICATE: b->k->duplicate++; break;
        default: b->k->rejected++; break;
        }
        if (b->env->progress) /* (audit-afv-deep F8: a page that moves while the inbox is taken) */
            b->env->progress(b->env->progress_ud, b->k->added + b->k->exists + b->k->duplicate + b->k->rejected);
        if ((nt->status == S_DUPLICATE || nt->status == S_REJECTED) && !nt->report_failed) /* final, reported */
            remove_note(b->env, b->a, nt);
    }
    if (!rc)
        journal_remove(b);
    return rc;
}

typedef struct {
    Batch *b;
    size_t base;
} Scan;

static int flush(Batch *b, size_t base)
{
    int rc = process(b);
    b->n = 0;
    b->n_cache = 0;
    afv_arena_release(b->a, base);
    return rc;
}

static int scan_note(void *ctx, const char *name, int is_dir)
{
    Scan *s = (Scan *)ctx;
    Batch *b = s->b;
    size_t len = strlen(name), n;
    char p[AFV_PATH_MAX], *json;
    Note *nt;
    int rc, synced;
    if (is_dir || len < 6 || strcmp(name + len - 5, ".json"))
        return 0; /* (media/, notetypes/, *.tmp, anything else) */
    if (b->env->stopped && b->env->stopped(b->env->stop_ud))
        return AFV_E_CANCELLED;
    if (b->n == AFV_INBOX_BATCH || afv_arena_free(b->a) < HEADROOM)
        if ((rc = flush(b, s->base)))
            return rc;
    nt = &b->notes[b->n];
    memset(nt, 0, sizeof(*nt));
    nt->dup_of = -1;
    memcpy(nt->client, b->client, strlen(b->client) + 1);
    if (!afv_name_id(name, len - 5)) {
        say(b->env, "inbox: a note file whose name breaks the interface's rules is left alone");
        return 0; /* (no outbox file can be named after it) */
    }
    memcpy(nt->id, name, len - 5);
    nt->id[len - 5] = '\0';
    {
        int64_t nid;
        int prev = read_result(b->env, b->a, nt->client, nt->id, &synced, &nid);
        if ((prev == S_DUPLICATE || prev == S_REJECTED) || ((prev == S_ADDED || prev == S_EXISTS) && synced)) {
            /* final already (a stop after the record): the report as the record has it, then the
             * removal that did not happen */
            Note tmp = *nt;
            if (report_from_record(b->env, b->a, nt->client, nt->id))
                return 0; /* (the card: the next sync tries again) */
            tmp.status = prev;
            if (!path(p, sizeof(p), "%s/inbox/%s/%s", b->env->root, nt->client, name) &&
                !afv_fs_read(b->env->fs, b->a, p, AFV_INBOX_JSON_MAX, 0, &json, &n))
                parse(b->a, &tmp, json, n);
            remove_note(b->env, b->a, &tmp);
            return 0;
        }
        nt->prev_added = prev == S_ADDED;
        nt->recovering = prev == S_NONE && journal_has(b->adding, nt->id);
    }
    if ((rc = path(p, sizeof(p), "%s/inbox/%s/%s", b->env->root, nt->client, name)))
        return 0;
    rc = afv_fs_read(b->env->fs, b->a, p, AFV_INBOX_JSON_MAX, 0, &json, &n);
    if (rc == AFV_FS_ABSENT)
        return 0;
    if (rc == AFV_E_TOO_LARGE) {
        nt->status = S_REJECTED;
        nt->message = "the file is over 64 KiB";
    } else if (rc) {
        return rc;
    } else if ((rc = parse(b->a, nt, json, n))) {
        return rc;
    }
    if (nt->unknown_v) {
        say(b->env, "inbox: a note of an interface version this app does not know is left in place");
        return 0;
    }
    b->n++;
    return 0;
}

typedef struct {
    const AfvInboxEnv *env;
    AfvArena *a;
    AfvInboxCounts *k;
    Batch *b;
    int finalize;
} Clients;

static int scan_client(void *ctx, const char *name, int is_dir)
{
    Clients *c = (Clients *)ctx;
    char dir[AFV_PATH_MAX];
    Scan s;
    int rc;
    if (!is_dir || !afv_name_client(name))
        return 0;
    if ((rc = path(dir, sizeof(dir), "%s/inbox/%s", c->env->root, name)))
        return 0;
    c->b->client = name;
    s.b = c->b;
    c->b->adding = journal_read(c->env, c->a, name, &c->b->adding_ms);
    s.base = afv_arena_mark(c->a);
    rc = c->env->fs->list(c->env->fs->ud, dir, scan_note, &s);
    if (!rc && c->b->n)
        rc = flush(c->b, s.base);
    c->b->n = 0;
    afv_arena_release(c->a, s.base);
    return rc;
}

int afv_inbox_add(const AfvInboxEnv *env, AfvArena *a, AfvInboxCounts *k)
{
    size_t mark = afv_arena_mark(a);
    char dir[AFV_PATH_MAX];
    Clients c;
    Batch *b;
    int rc;
    memset(k, 0, sizeof(*k));
    b = (Batch *)afv_arena_zalloc(a, sizeof(*b));
    if (!b || !(b->notes = (Note *)afv_arena_alloc(a, sizeof(Note) * AFV_INBOX_BATCH)))
        return AFV_E_OOM;
    b->env = env;
    b->a = a;
    b->k = k;
    c.env = env;
    c.a = a;
    c.k = k;
    c.b = b;
    c.finalize = 0;
    if ((rc = path(dir, sizeof(dir), "%s/inbox", env->root)))
        return rc;
    rc = env->fs->list(env->fs->ud, dir, scan_client, &c);
    afv_arena_release(a, mark);
    if (k->added + k->exists + k->duplicate + k->rejected)
        say(env, "inbox: %d added, %d already there, %d duplicates, %d rejected", k->added, k->exists, k->duplicate,
            k->rejected);
    return rc;
}

/* ---------------- finalisation and the pending count ---------------- */

typedef struct {
    const AfvInboxEnv *env;
    AfvArena *a;
    AfvInboxCounts *k;
    const char *client;
    int finalize;
    int pending;
    int unknown; /* files of a later version, left alone */
} Final;

static int final_note(void *ctx, const char *name, int is_dir)
{
    Final *f = (Final *)ctx;
    size_t len = strlen(name), mark = afv_arena_mark(f->a), n;
    char p[AFV_PATH_MAX], *json;
    int64_t nid;
    int synced, status;
    Note nt;
    if (is_dir || len < 6 || strcmp(name + len - 5, ".json") || !afv_name_id(name, len - 5))
        return 0;
    memset(&nt, 0, sizeof(nt));
    memcpy(nt.client, f->client, strlen(f->client) + 1);
    memcpy(nt.id, name, len - 5);
    nt.id[len - 5] = '\0';
    status = read_result(f->env, f->a, nt.client, nt.id, &synced, &nid);
    if (status != S_ADDED && status != S_EXISTS) {
        if (status == S_NONE) { /* not handed in yet: the next sync's, unless of a later version */
            char *str;
            int later = 0;
            if (!path(p, sizeof(p), "%s/inbox/%s/%s", f->env->root, nt.client, name) &&
                !afv_fs_read(f->env->fs, f->a, p, AFV_INBOX_JSON_MAX, 0, &json, &n) &&
                (str = (char *)afv_arena_alloc(f->a, n + 64)) != NULL)
                {
                    const char *why;
                    later = !file_check(f->a, json, n, &why) && top_v(json, n, str, n + 64) >= 2;
                }
            f->pending += !later;
            f->unknown += later;
        }
        afv_arena_release(f->a, mark);
        return 0;
    }
    if (!f->finalize) {
        f->pending++;
        afv_arena_release(f->a, mark);
        return 0;
    }
    if (!write_result(f->env, nt.client, nt.id, status, 1, nid, "")) { /* (a report that failed: the file stays, the next sync writes it) */
        if (!path(p, sizeof(p), "%s/inbox/%s/%s", f->env->root, nt.client, name) &&
            !afv_fs_read(f->env->fs, f->a, p, AFV_INBOX_JSON_MAX, 0, &json, &n))
            parse(f->a, &nt, json, n);
        remove_note(f->env, f->a, &nt);
        f->k->final_now++;
    } else {
        f->pending++;
    }
    afv_arena_release(f->a, mark);
    return 0;
}

static int final_client(void *ctx, const char *name, int is_dir)
{
    Final *f = (Final *)ctx;
    char dir[AFV_PATH_MAX];
    if (!is_dir || !afv_name_client(name) || path(dir, sizeof(dir), "%s/inbox/%s", f->env->root, name))
        return 0;
    f->client = name;
    return f->env->fs->list(f->env->fs->ud, dir, final_note, f);
}

static int walk_final(const AfvInboxEnv *env, AfvArena *a, AfvInboxCounts *k, int finalize, int *pending, int *unknown)
{
    char dir[AFV_PATH_MAX];
    Final f;
    AfvInboxCounts none;
    int rc;
    memset(&none, 0, sizeof(none));
    f.env = env;
    f.a = a;
    f.k = k ? k : &none;
    f.client = NULL;
    f.finalize = finalize;
    f.pending = 0;
    f.unknown = 0;
    if ((rc = path(dir, sizeof(dir), "%s/inbox", env->root)))
        return rc;
    rc = env->fs->list(env->fs->ud, dir, final_client, &f);
    *pending = f.pending;
    if (unknown)
        *unknown = f.unknown;
    return rc;
}

int afv_inbox_finalize(const AfvInboxEnv *env, AfvArena *a, AfvInboxCounts *k)
{
    int rc = walk_final(env, a, k, 1, &k->pending, &k->unknown);
    if (k->final_now)
        say(env, "inbox: %d notes final: the server has them", k->final_now);
    return rc;
}

int afv_inbox_pending(const AfvInboxEnv *env, AfvArena *a, int *pending, int *unknown)
{
    return walk_final(env, a, NULL, 0, pending, unknown);
}

/* ---------------- the Self-test page's dry run ---------------- */

typedef struct {
    const AfvInboxEnv *env;
    AfvArena *a;
    AfvInboxDry *out;
    const char *client;
} Dry;

static int dry_note(void *ctx, const char *name, int is_dir)
{
    Dry *d = (Dry *)ctx;
    size_t len = strlen(name), mark = afv_arena_mark(d->a), n;
    char p[AFV_PATH_MAX], *json;
    Note *nt;
    int rc;
    if (is_dir || len < 6 || strcmp(name + len - 5, ".json"))
        return 0;
    if (!afv_name_id(name, len - 5)) {
        d->out->left++;
        return 0;
    }
    d->out->notes++;
    if (!(nt = (Note *)afv_arena_alloc(d->a, sizeof(*nt))))
        return AFV_E_OOM;
    memset(nt, 0, sizeof(*nt));
    memcpy(nt->client, d->client, strlen(d->client) + 1);
    memcpy(nt->id, name, len - 5);
    nt->id[len - 5] = '\0';
    if (path(p, sizeof(p), "%s/inbox/%s/%s", d->env->root, d->client, name)) {
        afv_arena_release(d->a, mark);
        return 0;
    }
    rc = afv_fs_read(d->env->fs, d->a, p, AFV_INBOX_JSON_MAX, 0, &json, &n);
    if (rc == AFV_E_TOO_LARGE) {
        d->out->rejected++;
    } else if (!rc && !(rc = parse(d->a, nt, json, n))) {
        if (nt->unknown_v) {
            d->out->unknown++;
        } else if (nt->status) {
            d->out->rejected++;
        } else {
            int bad = 0;
            for (int m = 0; m < nt->n_media && !bad; m++) { /* (the media files there, at most 8 MiB, not empty) */
                uint64_t size = 0;
                bad = path(p, sizeof(p), "%s/inbox/%s/media/%s", d->env->root, d->client, nt->media[m]) ||
                      d->env->fs->size(d->env->fs->ud, p, &size) || !size || size > AFV_INBOX_MEDIA_MAX;
            }
            if (!bad && nt->definition) {
                char *def;
                size_t dl;
                const char *why = NULL;
                bad = path(p, sizeof(p), "%s/inbox/%s/notetypes/%s", d->env->root, d->client, nt->definition) ||
                      afv_fs_read(d->env->fs, d->a, p, AFV_INBOX_NOTETYPE_MAX, 0, &def, &dl) ||
                      check_definition(d->a, def, dl, nt, &why) != 0;
            }
            if (bad)
                d->out->rejected++;
            else
                d->out->ok++;
        }
    }
    afv_arena_release(d->a, mark);
    return rc < 0 && rc != AFV_E_TOO_LARGE && rc != AFV_FS_ABSENT ? rc : 0;
}

static int dry_client(void *ctx, const char *name, int is_dir)
{
    Dry *d = (Dry *)ctx;
    char dir[AFV_PATH_MAX];
    if (!is_dir)
        return 0;
    if (!afv_name_client(name)) {
        d->out->left++;
        return 0;
    }
    d->out->clients++;
    d->client = name;
    if (path(dir, sizeof(dir), "%s/inbox/%s", d->env->root, name))
        return 0;
    return d->env->fs->list(d->env->fs->ud, dir, dry_note, d);
}

int afv_inbox_dry_run(const AfvInboxEnv *env, AfvArena *a, AfvInboxDry *out)
{
    char dir[AFV_PATH_MAX];
    Dry d;
    memset(out, 0, sizeof(*out));
    d.env = env;
    d.a = a;
    d.out = out;
    d.client = NULL;
    if (path(dir, sizeof(dir), "%s/inbox", env->root))
        return AFV_E_SYNC_LOCAL;
    return env->fs->list(env->fs->ud, dir, dry_client, &d);
}

int afv_inbox_file_later(AfvArena *a, const char *json, size_t n)
{
    size_t mark = afv_arena_mark(a);
    const char *why;
    char *str;
    int rc = file_check(a, json, n, &why), later = 0;
    if (rc < 0)
        return rc;
    if (!rc) {
        if (!(str = (char *)afv_arena_alloc(a, n + 64))) {
            afv_arena_release(a, mark);
            return AFV_E_OOM;
        }
        later = top_v(json, n, str, n + 64) >= 2;
    }
    afv_arena_release(a, mark);
    return later;
}

size_t afv_inbox_later_arena(size_t n)
{
    /* file_check at its worst (a key every 4 bytes): the string buffer, the keys' copies, the key
     * records and the hash table (at most 4 slots a key, 16 B each), and the arena's alignment; top_v
     * runs after it has released them */
    size_t keys = n / 4 + 1;
    return (n + 64) + (n + 1) + sizeof(KeyRec) * (keys + 1) + 16 * (4 * keys + 4) + 8 * 64;
}
