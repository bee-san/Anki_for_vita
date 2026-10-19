/* The Inbox page's counts, read from the file interface (docs/interface.md): for each client (an app
 * that hands in notes), its notes in ROOT/inbox/<client>/<id>.json and their results in
 * ROOT/outbox/<client>/<id>.json. Read only: the engine adds the notes and writes the results; this
 * never opens a note, only lists the inbox and reads the small result files. A file that is not
 * <id>.json with a valid id (a *.tmp being written) is not counted; a result found only under its
 * <id>.json.old name (a writer stopped between its renames) counts, as the interface says to read it;
 * a result that is neither there nor under its .old name is looked for 3 times, 100 ms apart. A note
 * with no result that the engine would leave alone as a later version (afv_inbox_file_later) is counted
 * as unknown, and the Inbox page says to update the app (docs/interface.md, "Versions"). */
#ifndef AFV_APP_COUNTS_H
#define AFV_APP_COUNTS_H

#define AFV_COUNTS_CLIENTS 16       /* clients shown; the rest are counted in more_clients */
#define AFV_COUNTS_CLIENT_MAX 32    /* a client's name: 1-32 of [a-z0-9_-] */
#define AFV_COUNTS_ID_MAX 64        /* a note's id: 1-64 of [a-z0-9_-] */
#define AFV_COUNTS_RESULT_MAX 4096  /* a result file read at most (a longer one is unreadable) */
#define AFV_COUNTS_NOTE_MAX 65536   /* an inbox file's limit (src/core/inbox.h AFV_INBOX_JSON_MAX): read for its version */
#define AFV_COUNTS_SCAN_MAX 200000  /* directory entries one count reads at most */

typedef struct {
    char name[AFV_COUNTS_CLIENT_MAX + 1];
    int waiting;    /* in the inbox, no result yet */
    int unknown;    /* in the inbox with a "v" this app does not know: left alone (update the app) */
    int unsynced;   /* added (or there already), not on the server yet: the inbox file stays */
    int added;      /* added or there already, and on the server: final */
    int duplicate;  /* not added: its duplicate check matched a note (final) */
    int rejected;   /* not added: the file, its note type, a field or a medium is wrong (final) */
    int unreadable; /* result files that could not be read or understood */
} AfvCountsClient;

typedef struct {
    int rc;           /* 0, AFV_E_CANCELLED, or AFV_E_SYNC_LOCAL (a directory that could not be read) */
    int clients;      /* in c[], by name */
    int more_clients; /* past AFV_COUNTS_CLIENTS */
    int truncated;    /* stopped at AFV_COUNTS_SCAN_MAX entries */
    int files;        /* entries read */
    AfvCountsClient c[AFV_COUNTS_CLIENTS];
} AfvCounts;

/* Notes waiting in every client's inbox, by listing only (no file read): >= 0, or < 0 when the
 * inbox cannot be read. At most AFV_COUNTS_SCAN_MAX. */
int afv_counts_waiting(void);
/* Every client's counts. stopped (may be NULL) is asked between files; progress (may be NULL) gets
 * the entries read so far. Returns out->rc. */
int afv_counts_read(AfvCounts *out, int (*stopped)(void *ud), void (*progress)(void *ud, int files), void *ud);
/* The name is a client's ([a-z0-9_-], 1 to 32), and name ending in ".json" a note's file (n: its id's
 * length, then). */
int afv_counts_valid_client(const char *name);
int afv_counts_note_file(const char *name, int *n);

#endif
