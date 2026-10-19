/* The file interface's inbox and outbox (docs/interface.md): the notes clients hand in under
 * ROOT/inbox/<client>/, put into the collection through a store (src/core/store.h) once a sync has
 * brought the collection up to date, and their results: the app's own record in
 * ROOT/private/inbox/<client>/<id>.json (what later syncs decide by), then its report in
 * ROOT/outbox/<client>/<id>.json, both replaced by the .old rule. An inbox file goes only once its
 * result is final (duplicate, rejected, or added/exists once the server has it), so a full download
 * that replaces the collection adds an unsynced note again.
 *
 * Memory: the notes are read in batches into the caller's arena (each file at most 64 KiB, a note
 * type definition 256 KiB, a media file AFV_INBOX_MEDIA_MAX), and the duplicate check holds the
 * batch's keys and walks each note type's notes once: O(inbox), never O(collection). */
#ifndef AFV_INBOX_H
#define AFV_INBOX_H

#include <stdint.h>

#include "arena.h"
#include "fs.h"
#include "store.h"

#define AFV_INBOX_JSON_MAX (64u * 1024u)
#define AFV_INBOX_NOTETYPE_MAX (256u * 1024u)
#define AFV_INBOX_MEDIA_MAX (8u * 1024u * 1024u) /* one media file, read whole into the arena to compare and add */
#define AFV_INBOX_BATCH 128
#define AFV_INBOX_MEDIA_PER_NOTE 32
#define AFV_INBOX_DUP_FIELDS 4
#define AFV_INBOX_TAGS_MAX 32
#define AFV_INBOX_TAG_MAX 100              /* bytes of one tag */
#define AFV_INBOX_CREATED_MIN 1136073600LL /* 2006-01-01 */
#define AFV_INBOX_CREATED_MAX 4102444800LL /* 2100-01-01 */
#define AFV_INBOX_TEMPLATES_MAX 32

typedef struct {
    int added, exists, duplicate, rejected; /* this run's results */
    int inserted;                           /* notes the collection took in this run (new to it) */
    int final_now;                          /* results made final by afv_inbox_finalize */
    int pending;                            /* inbox notes whose result is not final */
    int unknown;                            /* inbox files of a later version, left alone */
} AfvInboxCounts;

typedef struct {
    const AfvFs *fs;
    const AfvStore *store;
    const char *root;      /* ROOT */
    int64_t now;           /* seconds UTC (the results' time) */
    void (*log)(void *ud, const char *line);
    void *log_ud;
    int (*stopped)(void *ud);
    void *stop_ud;
    void (*progress)(void *ud, int done); /* after each note's result (may be NULL) */
    void *progress_ud;
} AfvInboxEnv;

/* Every client's inbox into the collection, results to the outbox. 0, or < 0 (a store or file
 * error: the notes not done yet stay for the next sync; AFV_E_CANCELLED). */
int afv_inbox_add(const AfvInboxEnv *env, AfvArena *a, AfvInboxCounts *k);
/* After a sync the server took (a normal sync's finish, an accepted upload, no changes): every
 * inbox note whose result is added or exists becomes final (synced): the app's record and the report
 * written, then its <id>.json removed (its media files stay: they are the client's). Also counts what
 * is still pending. */
int afv_inbox_finalize(const AfvInboxEnv *env, AfvArena *a, AfvInboxCounts *k);
/* The inbox notes not final yet, and the files of a later version left alone (status.json's pending
 * and unknown), without changing anything. unknown may be NULL. */
int afv_inbox_pending(const AfvInboxEnv *env, AfvArena *a, int *pending, int *unknown);
/* The Self-test page's dry run: every client's inbox files read and checked by the interface's rules
 * that need no collection (the file, the limits, the names, the media files there, a definition),
 * counts only; nothing is written, removed or added. */
typedef struct {
    int clients;   /* inbox/<client>/ folders with a valid name */
    int notes;     /* note files with a valid id */
    int ok;        /* would be taken (the collection decides the rest: note type, fields, GUID, duplicates) */
    int rejected;  /* would be rejected by a rule checked here */
    int unknown;   /* of a later version, left in place */
    int left;      /* names that break the rules, left alone */
} AfvInboxDry;
int afv_inbox_dry_run(const AfvInboxEnv *env, AfvArena *a, AfvInboxDry *out);
/* The rule the app's Inbox page counts "for a newer app" by, as the sync applies it: a note file's n
 * bytes are of a later version of the interface (left in place) when they pass the malformed rules that
 * hold for every version (UTF-8, depth, a NUL, a key twice, a lone surrogate) and their top-level "v" is
 * 2 or more. 1 later, 0 not (pending, or rejected), AFV_E_OOM. The arena needs afv_inbox_later_arena(n)
 * bytes free (for n up to AFV_INBOX_JSON_MAX, 64 KiB: under 1.6 MiB on the host, 1.4 MiB on the Vita,
 * for a file of nothing but keys; a note of a few keys takes about 2 * n). */
int afv_inbox_file_later(AfvArena *a, const char *json, size_t n);
size_t afv_inbox_later_arena(size_t n);
/* The interface's GUID of a note without one: base91 (Anki's alphabet), most significant digit
 * first, of the first 64 bits (big-endian) of the SHA-256 of "<client>:<id>". */
void afv_inbox_derive_guid(const char *client, const char *id, char out[16]);

#endif
