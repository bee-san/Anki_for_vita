/* Anki for Vita's engine (docs/engine.md): what the app's Sync page (and the host tool) call, one
 * call at a time from one worker thread. Each call may take minutes, reports progress and stops
 * within a second or two of I/O when ui->stopped says so.
 *
 * Security (the owner's rules): the password goes to the server once, in afv_sync_sign_in, and is
 * never stored, copied beyond the call or logged; only the host key, the endpoint and the user name
 * are stored, in AFV_ACCOUNT, written atomically; sign out removes it. No log line, result text or
 * file outside AFV_PRIVATE holds a password, host key, session key, card field, vocabulary or media
 * name. HTTPS only, with full chain and host name checks against the pinned roots (plus
 * AFV_EXTRA_ROOTS for a self-hosted server's own CA); http:// only in a host build with
 * AFV_SYNC_ALLOW_HTTP.
 *
 * The file interface for other apps (docs/interface.md): notes from ROOT/inbox/<client>/ go into
 * the collection at the start of every sync, their results to ROOT/outbox/<client>/, and
 * ROOT/status.json and ROOT/interface.json say what the app is and how its last sync ended. */
#ifndef AFV_ENGINE_H
#define AFV_ENGINE_H

#include <stddef.h>
#include <stdint.h>

#include "arena.h"
#include "netio.h"
#include "sync.h"

#define AFV_APP_NAME "Anki for Vita"
#define AFV_APP_VERSION "0.1.0"
#define AFV_INTERFACE_VERSION 1
#define AFV_ANKIWEB "https://sync.ankiweb.net/"
#define AFV_ENDPOINT_MAX 256
#define AFV_USER_MAX 128
#define AFV_MESSAGE_MAX 256

/* The app's files, under the platform's root (ux0:data/Anki_for_vita on the Vita). */
#define AFV_PRIVATE "private"
#define AFV_ACCOUNT AFV_PRIVATE "/account.json"       /* {"v":1,"endpoint","user","hkey"} */
#define AFV_COLLECTION AFV_PRIVATE "/collection.anki2"
#define AFV_MEDIA_DIR AFV_PRIVATE "/media"
#define AFV_MEDIA_DB AFV_PRIVATE "/media.db"
#define AFV_EXTRA_ROOTS AFV_PRIVATE "/extra_roots.pem" /* optional: a self-hosted server's CA */

typedef struct {
    const char *root;        /* "ux0:data/Anki_for_vita", or the host's directory */
    const char *platform;    /* "vita", "host": the client string's last part */
    AfvNet *net;
    const AfvSyncFs *fs;
    void *ud;
    void (*log)(void *ud, const char *line); /* the app's private/log.txt */
    int allow_http;          /* only a host test build sets it */
    int media_download;      /* the media's download mode (default: record) */
} AfvPlatform;

/* Once, at the start: the platform, and ROOT/interface.json written. */
int afv_engine_start(const AfvPlatform *p);

/* The account as the page shows it: never the host key. */
typedef struct {
    int signed_in;
    char endpoint[AFV_ENDPOINT_MAX];
    char user[AFV_USER_MAX];  /* shown on the page; never logged */
    int64_t last_sync;        /* seconds UTC of the last successful sync, 0 = never */
} AfvSyncAccount;

int afv_sync_account_load(AfvSyncAccount *a);
/* Removes the stored key (and its temporary copy); the collection stays. */
int afv_sync_sign_out(void);

enum {
    AFV_SYNC_STAGE_CONNECT, AFV_SYNC_STAGE_SIGN_IN, AFV_SYNC_STAGE_CHECK, AFV_SYNC_STAGE_CARDS,
    AFV_SYNC_STAGE_SYNC, AFV_SYNC_STAGE_DOWNLOAD, AFV_SYNC_STAGE_UPLOAD, AFV_SYNC_STAGE_MEDIA,
    AFV_SYNC_STAGE_INDEX, AFV_SYNC_STAGES
};

typedef struct {
    void *ud;
    void (*progress)(void *ud, int stage, uint64_t done, uint64_t total); /* may be NULL */
    int (*stopped)(void *ud); /* may be NULL; 1: stop now (AFV_E_CANCELLED) */
} AfvSyncUi;

/* Signs in: the password goes to /sync/hostKey once; only the host key, the endpoint ("": AnkiWeb)
 * and the user name are stored. 0, or AFV_E_* with a sentence for the screen in msg. */
int afv_sync_sign_in(AfvArena *a, const char *endpoint, const char *user, const char *password, const AfvSyncUi *ui,
                     char *msg, size_t cap);

enum { AFV_SYNC_NORMAL, AFV_SYNC_FULL_DOWNLOAD, AFV_SYNC_FULL_UPLOAD };
enum { AFV_SYNC_NO_CHANGES, AFV_SYNC_SYNCED, AFV_SYNC_FULL_REQUIRED };

typedef struct {
    int rc;
    int outcome;               /* AFV_SYNC_* (rc == AFV_OK) */
    int upload_ok, download_ok; /* with FULL_REQUIRED */
    int notes_added, notes_present, notes_duplicate, notes_rejected; /* the inbox, this time */
    int notes_done;            /* inbox notes the server now has: their results final */
    int media_up, media_down, media_recorded;
    int64_t notes;             /* notes in the Vita's collection afterwards */
    int index_keys;            /* -1: no index written */
    char message[AFV_MESSAGE_MAX];
} AfvSyncResult;

/* One sync (the inbox's notes into the collection first). Signed out: AFV_E_SYNC_AUTH.
 * Interrupted at any point the collection is the one before or a consistent later one; the next
 * sync converges, and no inbox note becomes two notes. */
int afv_sync_run(AfvArena *a, int mode, const AfvSyncUi *ui, AfvSyncResult *r);

/* The arena afv_sync_sign_in and afv_sync_run need: a fixed number, whatever the collection. */
size_t afv_sync_arena_bytes(void);

/* The last run's peaks, for the measurements (bytes). */
typedef struct {
    int64_t sqlite_heap_peak;
    size_t work_arena_peak, zstd_workspace_peak, arena_total;
    uint64_t sent_bytes, recv_bytes;
    int requests;
} AfvSyncStats;
void afv_sync_stats(AfvSyncStats *st);

#endif
