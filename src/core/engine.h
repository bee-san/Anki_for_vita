/* Anki for Vita's engine (docs/engine.md): what the app's Sync page and the host tool call, one call
 * at a time from one worker thread, over Anki's own engine (rslib 26.09.3) behind the bridge's C ABI
 * (engine/rslib/bridge/include/afv_rslib.h). Each call may take minutes; it reports progress and
 * stops within a second or two of I/O once ui->stopped says so.
 *
 * Security (AGENTS.md): the password goes to the server once, in afv_sync_sign_in, and is never
 * stored, copied beyond the call or logged; only the host key, the endpoint and the user name are
 * kept, in AFV_ACCOUNT, replaced by the .old rule; sign out removes it and its copies. No log line,
 * result text or file outside AFV_PRIVATE holds a password, host key, user name, card field or media
 * name. HTTPS only (the bridge's rustls: the whole chain and the host name checked against Mozilla's
 * roots, plus AFV_EXTRA_ROOTS for a self-hosted server's own CA); http:// only in a host test build
 * of the bridge.
 *
 * The file interface (docs/interface.md): ROOT/inbox/<client>/ notes go into the collection at the
 * start of every sync, results to ROOT/outbox/<client>/, and ROOT/status.json and
 * ROOT/interface.json say what the app is and how its last sync ended.
 *
 * Memory: the engine's own working memory is the caller's arena, afv_sync_arena_bytes(), a fixed
 * number; Anki's engine allocates on its own heap beside it (AFV_BRIDGE_HEAP_ESTIMATE). */
#ifndef AFV_ENGINE_H
#define AFV_ENGINE_H

#include <stddef.h>
#include <stdint.h>

#include "arena.h"
#include "errors.h"
#include "fs.h"

#define AFV_APP_NAME "Anki for Vita"
/* The app's version (interface.json's app_version): a build may give its own, e.g. the test VPK's
 * -DAFV_APP_VERSION="0.1.0-test.1". */
#ifndef AFV_APP_VERSION
#define AFV_APP_VERSION "0.1.0"
#endif
#define AFV_ANKIWEB "https://sync.ankiweb.net/"
#define AFV_ENDPOINT_MAX 256
#define AFV_USER_MAX 128
#define AFV_PASSWORD_MAX 128
#define AFV_MESSAGE_MAX 256
/* The bridge's own heap at its peak, beside the arena [host-measured, anki-sync-rust's report on
 * Anki_for_vita #1: 7.06 MiB full download, 7.56 MiB normal sync, 5.59 MiB full upload at 50,000
 * notes; 6.05 MiB media, 20 MB in 340 files], before the largest media file's term: rslib holds a
 * media file whole, about AFV_BRIDGE_HEAP_PER_MEDIA_X10 / 10 times its size on top [host-measured
 * by audit-afv-engine at 8345f73: 43.6 MB for one 20 MiB file, 18.7 MB for an inbox file at its
 * 8 MiB cap]. docs/engine.md, Memory. */
#define AFV_BRIDGE_HEAP_ESTIMATE (8u * 1024u * 1024u)
#define AFV_BRIDGE_HEAP_PER_MEDIA_X10 21u

/* The app's files, under the platform's root (ux0:data/Anki_for_vita on the Vita). */
#define AFV_PRIVATE "private"
#define AFV_ACCOUNT AFV_PRIVATE "/account.json"       /* {"v":1,"endpoint","user","hkey"} */
#define AFV_COLLECTION AFV_PRIVATE "/collection.anki2"
#define AFV_MEDIA_DIR AFV_PRIVATE "/collection.media"
#define AFV_MEDIA_DB AFV_PRIVATE "/collection.media.db"
#define AFV_EXTRA_ROOTS AFV_PRIVATE "/extra_roots.pem" /* optional: a self-hosted server's CA */

typedef struct {
    const char *root;        /* "ux0:data/Anki_for_vita", or the host's directory */
    const AfvFs *fs;
    void *ud;
    void (*log)(void *ud, const char *line); /* the app's private/log.txt */
    int64_t (*unix_time)(void *ud);          /* seconds UTC; <= 0 when unknown */
    /* the Vita's: SceNet started before the first network call (src/vita/net.c); NULL on the host */
    int (*net_start)(void *ud);
} AfvPlatform;

/* Once, at the start: the platform, and ROOT/interface.json (and the directories) written. */
int afv_engine_start(const AfvPlatform *p);

/* The account as the page shows it: never the host key. */
typedef struct {
    int signed_in;
    char endpoint[AFV_ENDPOINT_MAX];
    char user[AFV_USER_MAX];  /* shown on the page; never logged */
    int64_t last_sync;        /* seconds UTC of the last successful sync, 0 = never */
    int extra_roots;          /* the account trusts AFV_EXTRA_ROOTS for its server (the screen says so) */
    int extra_roots_changed;  /* it does, but the file is not the one the user confirmed: refused until
                                 confirmed again (afv_sync_trust) */
} AfvSyncAccount;

int afv_sync_account_load(AfvSyncAccount *a);
/* Removes the stored key (and its temporary and backup copies); the collection stays. */
int afv_sync_sign_out(void);
/* A sync, a sign-in, afv_sync_trust and a sign-out run one at a time: another, from any thread, returns
 * AFV_E_BUSY at once. afv_sync_account_load and afv_sync_extra_roots_info may be called at any time. */

enum {
    AFV_SYNC_STAGE_CONNECT, AFV_SYNC_STAGE_SIGN_IN, AFV_SYNC_STAGE_CHECK, AFV_SYNC_STAGE_INBOX,
    AFV_SYNC_STAGE_SYNC, AFV_SYNC_STAGE_DOWNLOAD, AFV_SYNC_STAGE_UPLOAD, AFV_SYNC_STAGE_MEDIA,
    AFV_SYNC_STAGE_INDEX, AFV_SYNC_STAGES
};

typedef struct {
    void *ud;
    void (*progress)(void *ud, int stage, uint64_t done, uint64_t total); /* may be NULL */
    int (*stopped)(void *ud); /* may be NULL; 1: stop now (AFV_E_CANCELLED) */
} AfvSyncUi;

/* Signs in: the password goes to /sync/hostKey once; only the host key, the endpoint ("": AnkiWeb)
 * and the user name are stored. 0, or AFV_E_* with a sentence for the screen in msg. The caller
 * wipes its copy of the password. Mozilla's roots only (afv_sync_sign_in_trusting for a self-hosted
 * server's own CA). */
int afv_sync_sign_in(AfvArena *a, const char *endpoint, const char *user, const char *password, const AfvSyncUi *ui,
                     char *msg, size_t cap);

/* A self-hosted server's own CA, AFV_EXTRA_ROOTS (AGENTS.md, Security): any app can write that file,
 * so it is never trusted because it is there. It is off by default; the user turns it on for one
 * server after the Account screen showed what afv_sync_extra_roots_info read, and account.json then
 * pins the file's SHA-256 and that server's host name. It is used for that host only, never for
 * sync.ankiweb.net (nor any *.ankiweb.net), and a file whose SHA-256 has changed is refused until the
 * user confirms it again. */
typedef struct {
    int present;              /* the file is there and holds at least one PEM certificate */
    int certs;                /* the certificates in it (at most AFV_EXTRA_ROOTS_MAX bytes of file) */
    char subject[160];        /* the first one's subject: "CN=..., O=..., OU=..." (printable ASCII; others '?') */
    char fingerprint[96];     /* the first one's SHA-256 (of its DER), hex pairs joined by ':' */
    char file_sha256[65];     /* the file's SHA-256, lower-case hex: what afv_sync_trust pins */
} AfvExtraRoots;
#define AFV_EXTRA_ROOTS_MAX (64u * 1024u)
/* 0 with *out; AFV_E_TLS when the file holds more than one certificate (out->certs says how many, and
 * present is 0: only a file of one certificate can be trusted, the one the question shows). */
int afv_sync_extra_roots_info(AfvArena *a, AfvExtraRoots *out);
/* afv_sync_sign_in that also trusts AFV_EXTRA_ROOTS for this endpoint's host, when the file's
 * SHA-256 is trust_sha256 (what the user confirmed); the pin is stored with the account. NULL: the
 * same as afv_sync_sign_in. AFV_E_TLS without any network call for an AnkiWeb host, a file that is
 * not there or not the one confirmed. */
int afv_sync_sign_in_trusting(AfvArena *a, const char *endpoint, const char *user, const char *password,
                              const char *trust_sha256, const AfvSyncUi *ui, char *msg, size_t cap);
/* The signed-in account's pin: trust_sha256 (the file as it is now, confirmed again) or NULL (off). */
int afv_sync_trust(AfvArena *a, const char *trust_sha256);
/* The Self-test page's steps (a debug build): one call a step, on the worker with a job's arena, alone
 * (AFV_E_BUSY while a sync runs). 0 pass, < 0 fail; line: one sentence for the page and the log, with
 * counts and step names only (never a secret, a user name or card text).
 *   AFV_SELF_TLS: a TLS handshake and certificate check with tls_host, port 443, no request;
 *   AFV_SELF_ROOTS: the bundled roots' count and their pin;
 *   AFV_SELF_COLLECTION: a scratch collection made under private/selftest/, opened, closed, removed;
 *   AFV_SELF_INBOX: every client's inbox files read and checked by the interface's rules that need no
 *     collection, counts only, nothing changed;
 *   AFV_SELF_INDEX: every request read and its index built from the collection into nothing (no file
 *     written), keys counted.
 * tls_host may name a port ("localhost:58677"); NULL or "": sync.ankiweb.net. */
enum { AFV_SELF_TLS, AFV_SELF_ROOTS, AFV_SELF_COLLECTION, AFV_SELF_INBOX, AFV_SELF_INDEX, AFV_SELF_STEPS };
int afv_sync_self_test(AfvArena *a, int step, const char *tls_host, const AfvSyncUi *ui, char *line, size_t cap);

/* 1 when host is AnkiWeb's (sync.ankiweb.net, ankiweb.net or under it, any letter case): never a pin. */
int afv_host_is_ankiweb(const char *host);

enum { AFV_SYNC_NORMAL, AFV_SYNC_FULL_DOWNLOAD, AFV_SYNC_FULL_UPLOAD };
enum { AFV_SYNC_NO_CHANGES, AFV_SYNC_SYNCED, AFV_SYNC_FULL_REQUIRED };

typedef struct {
    int rc;
    int outcome;                /* AFV_SYNC_* (rc == AFV_OK) */
    int upload_ok, download_ok; /* with FULL_REQUIRED */
    int notes_added, notes_present, notes_duplicate, notes_rejected; /* the inbox, this time */
    int notes_done;             /* inbox notes the server now has: their results final */
    int notes_pending;          /* inbox notes not final */
    int media_up, media_down;
    int64_t notes;              /* notes in the Vita's collection afterwards */
    int index_keys;             /* -1: no index written (feat/dup-index wires the index in) */
    char message[AFV_MESSAGE_MAX];
} AfvSyncResult;

/* One sync, the inbox's notes into the collection first. Signed out (or the host key refused, which
 * signs out): AFV_E_SYNC_AUTH. Stopped at any point, the collection is the one before or a
 * consistent later one; the next sync converges, and no inbox note becomes two notes. */
int afv_sync_run(AfvArena *a, int mode, const AfvSyncUi *ui, AfvSyncResult *r);

/* The engine's arena for afv_sync_sign_in and afv_sync_run: a fixed number. */
size_t afv_sync_arena_bytes(void);

/* The last run's figures, for the measurements. */
typedef struct {
    size_t arena_peak, arena_total;
    uint64_t bridge_heap_peak; /* 0 unless the bridge was built with its heap counter */
    int64_t sqlite_heap_peak;
} AfvSyncStats;
void afv_sync_stats(AfvSyncStats *st);

#endif
