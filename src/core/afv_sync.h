/* The sync engine as the app's screens use it (src/app/), whichever engine implements it (issue #1:
 * Anki's rslib behind this C API, or the protocol in C). The screens call these from their one
 * worker thread, one call at a time, never from the drawing thread. A call may take minutes; it
 * reports progress, and returns AFV_E_CANCELLED within a second or two of I/O once ui->stopped
 * returns 1.
 *
 * Security (AGENTS.md, binding): the password goes to the server once, in afv_sync_sign_in, and is
 * never stored, copied beyond the call or logged. Only the server's host key and the endpoint are
 * stored, in AFV_ACCOUNT_PATH, written atomically; afv_sync_sign_out removes them and every
 * temporary or backup copy. No log line, message or file outside AFV_PRIVATE_DIR holds a password,
 * host key, session key, user name, card field, vocabulary or media name. HTTPS only, with the
 * whole chain verified and the host name checked against the pinned roots (and AFV_EXTRA_ROOTS_PATH,
 * for a self-hosted server's own CA); http:// only in a host build with AFV_SYNC_ALLOW_HTTP.
 *
 * Memory: the caller gives each call one block of afv_sync_work_bytes() bytes (allocated when the
 * call starts and freed when it ends). An engine in C does all its work in it; an engine that
 * allocates on its own keeps its peak within the same number. Either way the number is fixed,
 * whatever the collection's size (AGENTS.md: at most 64 MiB). */
#ifndef AFV_SYNC_H
#define AFV_SYNC_H

#include <stddef.h>
#include <stdint.h>

#include "afv_errors.h"

#define AFV_DATA_DIR "ux0:data/Anki_for_vita"
#define AFV_PRIVATE_DIR AFV_DATA_DIR "/private"
#define AFV_ACCOUNT_PATH AFV_PRIVATE_DIR "/account.json"       /* {"v":1,"endpoint","user","hkey"} */
#define AFV_COLLECTION_PATH AFV_PRIVATE_DIR "/collection.anki2"
#define AFV_EXTRA_ROOTS_PATH AFV_DATA_DIR "/extra_roots.pem"   /* optional, the user's: PEM certificates */
#define AFV_ANKIWEB_ENDPOINT "https://sync.ankiweb.net/"
#define AFV_ENDPOINT_MAX 256
#define AFV_USER_MAX 128       /* AnkiWeb's user name is an e-mail address */
#define AFV_PASSWORD_MAX 128
#define AFV_MESSAGE_MAX 256
#define AFV_CLIENT_MAX 33      /* a client's name (docs/interface.md), with its NUL */

/* The account as the screens show it: never the host key. */
typedef struct {
    int signed_in;                   /* a host key is stored */
    char endpoint[AFV_ENDPOINT_MAX]; /* the server: AnkiWeb's, a self-hosted one, or where it redirected */
    char user[AFV_USER_MAX];         /* shown on the Account screen; never logged */
    int64_t last_sync;               /* seconds UTC of the last sync that ended without an error, 0 = never */
} AfvSyncAccount;

/* 0 (a->signed_in 0 when there is no account), or < 0: the file is unreadable (the screen offers
 * Sign out, which removes it). */
int afv_sync_account_load(AfvSyncAccount *a);
/* Removes the stored host key and endpoint and their temporary and backup copies. The Vita's
 * collection stays (signing in to the same account uses it again). 0, or < 0 when a file could not
 * be removed (the screen says so). */
int afv_sync_sign_out(void);

/* Progress stages (the screens name them). */
enum {
    AFV_STAGE_CONNECT,   /* DNS, TCP, TLS */
    AFV_STAGE_SIGN_IN,
    AFV_STAGE_CHECK,     /* what the server needs (meta) */
    AFV_STAGE_INBOX,     /* the inbox's notes into the Vita's collection (done/total: notes) */
    AFV_STAGE_SYNC,      /* a normal sync: changes both ways (done/total: changes; total 0 = unknown) */
    AFV_STAGE_DOWNLOAD,  /* a full download (bytes) */
    AFV_STAGE_UPLOAD,    /* a full upload (bytes) */
    AFV_STAGE_MEDIA,     /* media files (files) */
    AFV_STAGE_INDEX,     /* the duplicate indexes (notes) */
    AFV_STAGES
};

typedef struct {
    void *ud;
    void (*progress)(void *ud, int stage, uint64_t done, uint64_t total); /* may be NULL */
    int (*stopped)(void *ud); /* may be NULL; 1: stop now (the call returns AFV_E_CANCELLED) */
} AfvSyncUi;

/* The working memory every call below needs: a fixed number of bytes, whatever the collection's size. */
size_t afv_sync_work_bytes(void);

/* Signs in. The password is sent to the server's /sync/hostKey once; on success only the host key
 * and the endpoint (endpoint "" or NULL: AFV_ANKIWEB_ENDPOINT) are stored. Returns 0, or AFV_E_* with
 * one or two sentences for the screen in msg: a wrong user name or password, no network, a
 * certificate refused and why, the console's clock, the server's own message. The caller wipes its
 * copy of the password when this returns. */
int afv_sync_sign_in(void *work, size_t work_size, const char *endpoint, const char *user,
                     const char *password, const AfvSyncUi *ui, char *msg, size_t cap);

/* What a sync does. */
enum {
    AFV_SYNC_NORMAL,        /* the inbox's notes into the collection, a normal sync, media, the indexes;
                             * when the server needs a full sync, only say so (AFV_OUTCOME_FULL_REQUIRED) */
    AFV_SYNC_FULL_DOWNLOAD, /* replace the Vita's collection with the server's (once the downloaded file
                             * is checked), then the inbox, a normal sync, media, the indexes */
    AFV_SYNC_FULL_UPLOAD    /* the inbox into the Vita's collection, then replace the server's with it,
                             * media, the indexes: only when the last check allowed it (upload_ok);
                             * else AFV_E_UNSAFE_FULL and nothing changes */
};
/* How a sync that returned AFV_OK ended. */
enum {
    AFV_OUTCOME_NO_CHANGES,   /* nothing to do either way */
    AFV_OUTCOME_SYNCED,       /* changes went one way or both */
    AFV_OUTCOME_FULL_REQUIRED /* the two collections cannot be merged: the screen asks which way */
};

typedef struct {
    int rc;               /* AFV_OK, or AFV_E_* (AFV_E_AUTH: the screen offers Sign in again) */
    int outcome;          /* AFV_OUTCOME_* (with rc == AFV_OK) */
    int upload_ok, download_ok; /* with AFV_OUTCOME_FULL_REQUIRED: the directions that are safe */
    /* the inbox (docs/interface.md), all clients together: */
    int notes_added;      /* new notes in the Vita's collection this time */
    int notes_exists;     /* a note with the same GUID was there already */
    int notes_duplicate;  /* not added: their duplicate_check found a note */
    int notes_rejected;   /* not added: something in them is wrong (each one's outbox message says what) */
    int notes_final;      /* inbox notes whose result became final this time (their inbox files removed) */
    int media_up, media_down;
    int notes;            /* notes in the Vita's collection afterwards */
    int indexes;          /* duplicate indexes written afterwards */
    char message[AFV_MESSAGE_MAX]; /* one or two sentences for the screen; the server's own message,
                                    * when it sent one, is in it as given */
} AfvSyncResult;

/* One sync. Not signed in: AFV_E_NOT_SIGNED_IN. Stopped at any point (cancel, an error, the app
 * closed, the power), the Vita's collection is the one before the sync or a consistent later one;
 * the next sync converges, and no inbox note becomes two notes. Returns r->rc. */
int afv_sync_run(void *work, size_t work_size, int mode, const AfvSyncUi *ui, AfvSyncResult *r);

/* The Inbox screen's counts for one client (docs/interface.md): its inbox files, and its outbox
 * results by status. No note is read beyond what the counts need. */
typedef struct {
    char client[AFV_CLIENT_MAX];
    int pending;          /* notes in its inbox */
    int added, exists, duplicate, rejected; /* results in its outbox */
    int not_synced;       /* of those, added or exists but not on the server yet */
} AfvInboxCounts;
/* The clients found in the inbox and the outbox, at most max: their number, or < 0. */
int afv_inbox_counts(AfvInboxCounts *out, int max);

#endif
