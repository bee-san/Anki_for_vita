/* What the inbox needs of the collection (src/core/inbox.c), as calls the engine implements over
 * the rslib bridge (src/core/store_rslib.c) and the tests over a fake. Each call is one of the
 * bridge's; none keeps a pointer it was given. */
#ifndef AFV_STORE_H
#define AFV_STORE_H

#include <stddef.h>
#include <stdint.h>

#define AFV_FIELDS_MAX 64
#define AFV_FIELD_NAMES_MAX 4096 /* a note type's field names, joined by 0x1F */
#define AFV_STORE_NONE 1         /* notetype_find: no such note type */

typedef struct {
    int64_t id;
    int cloze;                       /* its cards come from cloze numbers (rslib makes them) */
    int sortf;
    int n_fields;
    char names[AFV_FIELD_NAMES_MAX]; /* the field names, each NUL-terminated, in order */
    const char *field[AFV_FIELDS_MAX];
} AfvNotetype;

enum { AFV_MEDIA_ABSENT = 0, AFV_MEDIA_SAME = 1, AFV_MEDIA_DIFFERENT = 2 };

typedef struct {
    int64_t notetype_id;
    const char *deck;                /* by name, made when missing */
    const char *const *fields;       /* in the note type's order, n_fields of them */
    int n_fields;
    const char *guid;
    const char *tags;                /* space-separated */
    int64_t created;                 /* seconds UTC: the note's id and mod */
} AfvStoreNote;

typedef struct {
    void *ud;
    /* By id (when nonzero), else by name. 0, AFV_STORE_NONE, or < 0. */
    int (*notetype_find)(void *ud, int64_t id, const char *name, AfvNotetype *out);
    /* A schema-11 note type definition added as a new note type (checked as rslib checks one):
     * 0 and *out, AFV_E_PARSE for one rslib refuses, or < 0. */
    int (*notetype_add)(void *ud, const char *json, size_t len, AfvNotetype *out);
    /* Every note of the note type to fn (its fields joined by 0x1F); fn < 0 stops. */
    int (*notes_foreach)(void *ud, int64_t ntid,
                         int (*fn)(void *ctx, int64_t nid, const char *guid, const char *flds, size_t len), void *ctx);
    /* Adds the note and its cards; *existed: its GUID was in the collection (nothing added, *nid
     * the existing note's). 0 or < 0. */
    int (*add_note)(void *ud, const AfvStoreNote *n, int64_t *nid, int *existed);
    /* The collection's media file of that name against these bytes: AFV_MEDIA_*. 0 or < 0. */
    int (*media_status)(void *ud, const char *name, const void *data, size_t len, int *status);
    int (*add_media)(void *ud, const char *name, const void *data, size_t len);
    /* Removes the collection's media file of that name: only for this app's own leftover (an add that
     * stopped midway, docs/engine.md), never another program's file. 0 or < 0. */
    int (*remove_media)(void *ud, const char *name);
    /* 1 when the collection's media database has an entry for the name, 0 when not (a file there with
     * no entry is a leftover of an add of an earlier build that stopped), < 0. May be NULL. */
    int (*media_registered)(void *ud, const char *name);
} AfvStore;

#endif
