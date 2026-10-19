/* Anki for Vita's local copy of the collection (docs/engine.md): a schema-11
 * collection.anki2 (rslib storage/schema11.sql: notes, cards, revlog, graves, and the col row
 * whose JSON columns hold the note types, decks, deck options, configuration and tags), opened
 * with the pinned SQLite on a fixed heap, one connection on one thread. It holds what the sync
 * reads and writes as rslib does (references: rslib/src/sync/collection/, rslib/src/storage/):
 * timestamps and USNs, pending objects (usn -1), graves, the merges of changes and chunks, the
 * sanity counts, the preparation for a full upload; the mined notes go in through add.h.
 *
 * Memory: SQLite allocates only from the block given to afv_col_global_init (memsys5); the
 * collection's JSON columns are parsed as streams (src/core/jstream.h) and rewritten into the
 * caller's arena, so a sync needs the col row's size about three times (SQLite's copy of the
 * row, the rewritten column, the row SQLite writes back): AFV_COL_ROW_MAX is the documented
 * cap, checked with a clear error. Notes, cards and revlog rows are read and written one at a
 * time, whatever their number. */
#ifndef AFV_COL_H
#define AFV_COL_H

#include <stddef.h>
#include <stdint.h>

#include "arena.h"
#include "jstream.h"

struct sqlite3;
struct sqlite3_stmt;

#define AFV_COL_ROW_MAX (3u * 1024u * 1024u) /* the col row's JSON columns together */
#define AFV_COL_NOTETYPES_MAX 4096
#define AFV_COL_PATH_MAX 256

/* rslib's GraveKind */
enum { AFV_GRAVE_CARD = 0, AFV_GRAVE_NOTE = 1, AFV_GRAVE_DECK = 2 };

typedef struct {
    int64_t mod, scm, ls, crt; /* milliseconds (mod, scm, ls), seconds (crt) */
    int64_t usn;               /* the server's USN at the last sync (col.usn) */
    int empty;                 /* no cards */
} AfvColMeta;

typedef struct {
    int64_t cards, notes, revlog, graves, notetypes, decks, deck_config;
} AfvColCounts;

/* A note type's facts the merges and the mined notes need. */
typedef struct {
    int64_t id, mod, usn;
    int nflds, ntmpls, sortf;
} AfvColNotetype;

typedef struct {
    struct sqlite3 *db;
    char path[AFV_COL_PATH_MAX];
    int in_trx;
    /* the note types (id, field count, sort field), for the chunks' notes: in the arena */
    AfvColNotetype *nts;
    int n_nts;
    /* prepared statements of the chunk loops */
    struct sqlite3_stmt *st_note_get, *st_note_put, *st_card_get, *st_card_put, *st_revlog_put;
    char err[160];             /* the last SQLite error, for the log (no content) */
} AfvCol;

/* SQLite on the caller's block (once per process; the block lives as long as SQLite is used).
 * vfs: NULL for the platform's default (the host's), else the name registered by the caller. */
int afv_col_global_init(void *heap, size_t heap_size);
/* SQLite's own heap: in use now and its high-water mark since the last reset (bytes). */
void afv_col_heap(int64_t *used, int64_t *peak, int reset);

/* Opens an existing collection and checks it is schema 11 with Anki's tables. AFV_OK, AFV_E_DB
 * (not openable, or not a schema-11 collection; c->err says what). */
int afv_col_open(AfvCol *c, const char *path);
void afv_col_close(AfvCol *c);
/* A downloaded collection's full check before it replaces the local one: PRAGMA
 * integrity_check, schema 11, the tables and their columns, one col row, JSON objects in its
 * columns. 0 or AFV_E_DB. */
int afv_col_verify_file(const char *path, AfvArena *a, char *why, size_t cap);

int afv_col_meta(AfvCol *c, AfvColMeta *m);
int afv_col_begin(AfvCol *c);
int afv_col_commit(AfvCol *c);
void afv_col_rollback(AfvCol *c);

/* ---- graves (rslib collection/graves.rs) ---- */
/* The graves of usn -1, each to fn (kind, id), then their usn set to usn. */
int afv_col_pending_graves(AfvCol *c, int64_t usn, int (*fn)(void *ud, int kind, int64_t id), void *ud);
/* A grave from the server: the object removed, and a grave of the server's usn. Decks are
 * removed from col.decks by afv_col_remove_decks (one rewrite for all of them). */
int afv_col_apply_grave(AfvCol *c, int kind, int64_t id, int64_t usn);
int afv_col_remove_decks(AfvCol *c, AfvArena *a, const int64_t *ids, int n);

/* ---- the unchunked changes (rslib collection/changes.rs) ---- */
enum { AFV_COL_NOTETYPES = 1, AFV_COL_DECKS = 2, AFV_COL_DCONF = 3 };
/* The objects of usn -1 in a JSON column (kind), each written to out as JSON (with its usn
 * set to usn) separated by commas, and the column rewritten with their usn set to usn. *n:
 * how many. */
int afv_col_pending_objects(AfvCol *c, AfvArena *a, int kind, int64_t usn, AfvSink *out, int *n);
/* The tags of usn -1, as JSON strings separated by commas, and their usn set to usn. */
int afv_col_pending_tags(AfvCol *c, AfvArena *a, int64_t usn, AfvSink *out, int *n);
/* col.conf's JSON object (the whole configuration, as rslib's changed_config sends it), and
 * its crt. */
int afv_col_config(AfvCol *c, AfvSink *out, int64_t *crt);

/* The server's objects, staged during its applyChanges response and merged after it. */
int afv_col_stage_begin(AfvCol *c);
/* One object (raw JSON of n bytes) of kind: its id, mod, and for a note type its field and
 * template counts are read from it. */
int afv_col_stage_object(AfvCol *c, AfvArena *a, int kind, const char *json, size_t n);
int afv_col_stage_tag(AfvCol *c, const char *tag);
/* The server's config (when the Vita's collection is not the newer: rslib sends it whole). */
int afv_col_stage_conf(AfvCol *c, const char *json, size_t n);
/* Merges the staged objects as rslib merges them (an equal or newer mod wins; a note type whose
 * field or template count changed: AFV_E_SYNC_STATE; names made unique with "+", the renamed
 * object's mod now, seconds), then the staged config and crt (0: none). usn: the server's. */
int afv_col_merge_staged(AfvCol *c, AfvArena *a, int64_t usn, int64_t now, int64_t crt);
void afv_col_stage_end(AfvCol *c);

/* ---- the chunks (rslib collection/chunks.rs) ---- */
/* Loads the note types' field counts (after the merge) for afv_col_put_note. */
int afv_col_load_notetypes(AfvCol *c, AfvArena *a);
/* A revlog row from the server (INSERT OR IGNORE). */
int afv_col_put_revlog(AfvCol *c, const int64_t v[9]);
/* A card from the server when the local one is absent, not pending, or older. v: id, nid,
 * did, ord, mod, usn, type, queue, due, ivl, factor, reps, lapses, left, odue, odid, flags;
 * data: its data column. */
int afv_col_put_card(AfvCol *c, const int64_t v[17], const char *data);
/* A note from the server under the same rule; its sort field and checksum computed as rslib's
 * prepare_for_update does (AFV_E_SYNC when its field count is not its note type's). */
int afv_col_put_note(AfvCol *c, AfvArena *a, int64_t id, const char *guid, int64_t mid, int64_t mod, int64_t usn,
                     const char *tags, const char *flds, size_t flds_len, int64_t flags, const char *data);
/* Up to max pending rows of a table ("revlog", "cards", "notes") written to out as the chunk's
 * JSON elements, their usn set to usn. *n: how many. */
int afv_col_pending_chunk(AfvCol *c, const char *table, int64_t usn, int max, AfvSink *out, int *n);

/* ---- the end of a sync ---- */
int afv_col_counts(AfvCol *c, AfvArena *a, AfvColCounts *k);
/* rslib finalize_sync: ls and mod to the server's time, usn to its usn + 1. */
int afv_col_finish(AfvCol *c, int64_t server_mtime, int64_t server_usn);
/* rslib set_schema_modified: the next sync is a full one. */
int afv_col_set_schema_modified(AfvCol *c, int64_t now_ms);
/* rslib before_upload: graves cleared, pending objects to usn 0, usn + 1, scm and ls now. */
int afv_col_before_upload(AfvCol *c, AfvArena *a, int64_t now_ms);

/* ---- JSON columns (also for ankiadd.c) ---- */
typedef struct {
    size_t at, len;           /* a scalar's bytes in the member's raw value; len 0: absent */
} AfvColSpan;

typedef struct {
    const char *key;          /* the member's name, unescaped (NUL-terminated; key_trunc when cut) */
    int key_trunc;
    const char *raw_key;      /* its name's JSON bytes (quotes included) in the column */
    size_t raw_key_len;
    const char *raw;          /* its value's bytes in the column */
    size_t raw_len;
    int is_object;
    int64_t id, mod, usn;
    int has_id, has_mod, has_usn;
    AfvColSpan usn_at, mod_at, name_at;
    int nflds, ntmpls, sortf, dyn;
    char name[256];           /* "name", unescaped (name_trunc when cut) */
    int name_trunc;
} AfvColMember;

/* Reads col.<column> ("models", "decks", "dconf", "conf", "tags") and calls fn for each member
 * of its object (fn returns < 0 to stop with that error, 1 to stop). */
int afv_col_scan(AfvCol *c, const char *column, int (*fn)(void *ud, const AfvColMember *m), void *ud);
/* Adds or replaces one member (key, raw JSON value) of col.<column>. */
int afv_col_put_member(AfvCol *c, AfvArena *a, const char *column, const char *key, const char *raw, size_t n);
/* Sets col.mod (milliseconds). */
int afv_col_set_mod(AfvCol *c, int64_t mod_ms);

/* rslib's strip_html_preserving_media_filenames for the sort field and checksum (the common
 * HTML: tags, comments, style and script, media file names kept, the frequent entities). */
size_t afv_col_strip_html(const char *html, size_t n, char *out, size_t cap);
/* rslib field_checksum: the first 32 bits of the SHA-1. */
uint32_t afv_col_field_checksum(const char *text, size_t n);

#endif
