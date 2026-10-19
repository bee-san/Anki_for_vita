#include "store_rslib.h"

#include <string.h>

#include "errors.h"

static int map(int rc)
{
    switch (rc) {
    case RSL_OK: return 0;
    case RSL_E_NOT_FOUND: return AFV_STORE_NONE;
    case RSL_E_ARG: return AFV_E_PARSE;
    case RSL_E_CANCELLED: return AFV_E_CANCELLED;
    default: return AFV_E_SYNC_LOCAL;
    }
}

/* The note type's facts: its id, kind, sort field and field names (0x1F-joined by the bridge). */
static int fill(rsl_ctx *ctx, int64_t id, const char *names, uint32_t count, AfvNotetype *out)
{
    rsl_notetype_info info;
    size_t n = strlen(names);
    char *p;
    memset(out, 0, sizeof(*out));
    if (count < 1 || count > AFV_FIELDS_MAX || n >= sizeof(out->names))
        return AFV_E_TOO_LARGE; /* (the note is rejected) */
    memset(&info, 0, sizeof(info));
    if (rsl_notetype_get(ctx, id, &info) != RSL_OK || info.field_count != count)
        return AFV_E_SYNC_LOCAL;
    out->id = id;
    out->cloze = info.kind == RSL_NOTETYPE_CLOZE;
    out->sortf = (int)info.sort_field;
    memcpy(out->names, names, n + 1);
    p = out->names;
    for (uint32_t i = 0; i < count; i++) {
        char *sep = strchr(p, 0x1F);
        out->field[out->n_fields++] = p;
        if (!sep)
            break;
        *sep = '\0';
        p = sep + 1;
    }
    return out->n_fields == (int)count ? 0 : AFV_E_SYNC_LOCAL;
}

static int nt_find(void *ud, int64_t id, const char *name, AfvNotetype *out)
{
    AfvStoreRslib *s = (AfvStoreRslib *)ud;
    char names[AFV_FIELD_NAMES_MAX];
    int64_t found = 0;
    uint32_t count = 0;
    int rc = rsl_notetype_find(s->ctx, id, id ? NULL : name, &found, names, sizeof(names), &count);
    if (rc == RSL_E_ARG && (id || (name && name[0])))
        return AFV_E_TOO_LARGE; /* (the field names do not fit: the note is rejected) */
    if (rc != RSL_OK)
        return map(rc);
    return fill(s->ctx, found, names, count, out);
}

static int nt_add(void *ud, const char *json, size_t len, AfvNotetype *out)
{
    AfvStoreRslib *s = (AfvStoreRslib *)ud;
    char names[AFV_FIELD_NAMES_MAX];
    int64_t id = 0, found = 0;
    uint32_t count = 0;
    int rc = rsl_notetype_add_schema11(s->ctx, json, len, &id);
    if (rc != RSL_OK)
        return rc == RSL_E_ARG ? AFV_E_PARSE : map(rc);
    if ((rc = rsl_notetype_find(s->ctx, id, NULL, &found, names, sizeof(names), &count)) != RSL_OK)
        return map(rc);
    return fill(s->ctx, found, names, count, out);
}

typedef struct {
    int (*fn)(void *ctx, int64_t nid, const char *guid, const char *flds, size_t len);
    void *ctx;
} Each;

static int each(void *user, int64_t nid, const char *guid, const char *flds, size_t len)
{
    Each *e = (Each *)user;
    return e->fn(e->ctx, nid, guid, flds, len) < 0 ? 1 : 0;
}

static int foreach(void *ud, int64_t ntid, int (*fn)(void *ctx, int64_t nid, const char *guid, const char *flds, size_t len),
                   void *ctx)
{
    AfvStoreRslib *s = (AfvStoreRslib *)ud;
    Each e = {fn, ctx};
    return map(rsl_notes_foreach(s->ctx, ntid, each, &e));
}

static int add_note(void *ud, const AfvStoreNote *n, int64_t *nid, int *existed)
{
    AfvStoreRslib *s = (AfvStoreRslib *)ud;
    rsl_note note;
    int32_t dup = RSL_DUP_NONE;
    int rc;
    memset(&note, 0, sizeof(note));
    note.notetype_id = n->notetype_id;
    note.deck = n->deck;
    note.fields = n->fields;
    note.field_count = (uint32_t)n->n_fields;
    note.guid = n->guid;
    note.tags = n->tags;
    note.created = n->created;
    rc = rsl_add_note(s->ctx, &note, 0, nid, &dup);
    *existed = dup == RSL_DUP_GUID;
    return map(rc);
}

static int media_status(void *ud, const char *name, const void *data, size_t len, int *status)
{
    AfvStoreRslib *s = (AfvStoreRslib *)ud;
    int32_t st = 0;
    int rc = rsl_media_status(s->ctx, name, data, len, &st);
    *status = st == RSL_MEDIA_SAME ? AFV_MEDIA_SAME : st == RSL_MEDIA_DIFFERENT ? AFV_MEDIA_DIFFERENT : AFV_MEDIA_ABSENT;
    return map(rc);
}

static int add_media(void *ud, const char *name, const void *data, size_t len)
{
    AfvStoreRslib *s = (AfvStoreRslib *)ud;
    char final_name[256];
    int rc = rsl_add_media(s->ctx, name, data, len, final_name, sizeof(final_name));
    if (rc != RSL_OK)
        return map(rc);
    /* (rslib renames a different file of a name in use: the inbox checked SAME/ABSENT first) */
    return strcmp(final_name, name) ? AFV_E_SYNC_LOCAL : 0;
}

static int remove_media(void *ud, const char *name)
{
    AfvStoreRslib *s = (AfvStoreRslib *)ud;
    char p[AFV_PATH_MAX];
    size_t d = strlen(s->media_dir), n = strlen(name);
    if (d + 1 + n + 1 > sizeof(p))
        return AFV_E_SYNC_LOCAL;
    memcpy(p, s->media_dir, d);
    p[d] = '/';
    memcpy(p + d + 1, name, n + 1);
    return s->fs->remove(s->fs->ud, p) ? AFV_E_SYNC_LOCAL : 0;
}

static int media_registered(void *ud, const char *name)
{
    AfvStoreRslib *s = (AfvStoreRslib *)ud;
    int32_t reg = 1;
    int rc = rsl_media_registered(s->ctx, name, &reg);
    return rc != RSL_OK ? map(rc) : reg != 0;
}

void afv_store_rslib(AfvStoreRslib *s, AfvStore *store, rsl_ctx *ctx, const AfvFs *fs, const char *media_dir)
{
    s->ctx = ctx;
    s->fs = fs;
    s->media_dir = media_dir;
    memset(store, 0, sizeof(*store));
    store->ud = s;
    store->notetype_find = nt_find;
    store->notetype_add = nt_add;
    store->notes_foreach = foreach;
    store->add_note = add_note;
    store->media_status = media_status;
    store->add_media = add_media;
    store->remove_media = remove_media;
    store->media_registered = media_registered;
}
