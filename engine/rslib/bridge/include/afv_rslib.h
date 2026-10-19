/* afv_rslib.h: Anki's own engine (rslib 26.09.3, AGPL-3.0-or-later) behind a small C ABI.
 *
 * The rslib engine prototype of Anki for Vita (engine/rslib/; bee-san/Anki_for_vita #1). Every call
 * blocks the calling thread until it is done; one rsl_ctx is used by one thread at a time. The
 * engine starts no thread of its own except tokio's blocking pool for DNS (at most one thread,
 * which exits 10 s after its last lookup).
 *
 * Secrets: the password is only passed to rsl_login and never kept; the host key (hkey) is
 * returned to the caller, who stores it, and is passed back in rsl_auth. Neither is ever written
 * to a log or into an error message (the bridge installs no log subscriber, and scrubs both from
 * every message it returns).
 *
 * TLS: https:// only (an http:// endpoint is refused unless the bridge was built with the
 * `insecure-http` feature, for host tests), rustls with certificate chain and host name
 * verification against the roots compiled in (webpki-roots, Mozilla's set, pinned by Cargo.lock)
 * and/or a PEM file of extra roots (a self-hosted server's own CA). */
#ifndef AFV_RSLIB_H
#define AFV_RSLIB_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RSL_ABI_VERSION 1

/* Results: 0 or a negative code. rsl_last_error() has a message without secrets. */
enum {
    RSL_OK = 0,
    RSL_E_ARG = -1,            /* a bad argument: NULL, not UTF-8, a bad URL, http:// refused */
    RSL_E_STATE = -2,          /* no collection open, or one open already */
    RSL_E_AUTH = -3,           /* wrong user name or password, or the hkey was refused (403) */
    RSL_E_NETWORK = -4,        /* offline, DNS, connection refused, timeout */
    RSL_E_TLS = -5,            /* the server's certificate was refused (chain, name, dates) */
    RSL_E_SERVER = -6,         /* the server's own message, or a server error (5xx) */
    RSL_E_CONFLICT = -7,       /* the server is busy with another sync of this account (409) */
    RSL_E_CLIENT_TOO_OLD = -8, /* the server wants a newer client (501) */
    RSL_E_CLOCK = -9,          /* the device's clock is too far off */
    RSL_E_SANITY = -10,        /* the sanity check failed: the next sync must be a full sync */
    RSL_E_TOO_LARGE = -11,     /* the collection is over the server's upload limit */
    RSL_E_CANCELLED = -12,     /* the progress callback asked to stop */
    RSL_E_DB = -13,            /* SQLite: a damaged or unreadable collection */
    RSL_E_IO = -14,            /* the file system */
    RSL_E_NOT_FOUND = -15,     /* no such note type */
    RSL_E_INTERNAL = -99
};

/* rsl_config.flags */
#define RSL_TLS_NO_BUILTIN_ROOTS 0x1u /* trust only the roots in extra_ca_pem */

typedef struct rsl_config {
    uint32_t size;               /* sizeof(rsl_config) */
    uint32_t flags;              /* RSL_TLS_* */
    const char *extra_ca_pem;    /* a PEM file of extra trusted roots, or NULL */
    uint32_t io_timeout_secs;    /* a stalled transfer fails after this; 0: rslib's 30 s */
    uint32_t sqlite_cache_kib;   /* the collection's SQLite page cache; 0: rslib's 40 MiB. It also
                                    bounds VACUUM's copy before a full upload (SQLite gives the
                                    copy the collection's cache size) */
    uint32_t sqlite_soft_heap_kib; /* SQLite's soft heap limit (it frees clean cached pages to stay
                                    under it: the downloaded file's integrity check); 0: none */
} rsl_config;

typedef struct rsl_auth {
    const char *endpoint;        /* "https://host[:port]/[path/]", e.g. a self-hosted server */
    const char *hkey;            /* from rsl_login */
} rsl_auth;

/* Progress, polled every 100 ms during a network call. */
enum { RSL_PROGRESS_NONE = 0, RSL_PROGRESS_NORMAL = 1, RSL_PROGRESS_FULL = 2, RSL_PROGRESS_MEDIA = 3 };
typedef struct rsl_progress {
    int32_t kind;                /* RSL_PROGRESS_* */
    int32_t stage;               /* normal sync: 0 connecting, 1 syncing, 2 finalizing */
    uint64_t transferred;        /* full sync: bytes so far */
    uint64_t total;              /* full sync: bytes in all */
    uint32_t local_update, local_remove, remote_update, remote_remove; /* normal sync */
    uint32_t media_checked, media_downloaded, media_uploaded, media_removed; /* media sync */
} rsl_progress;
/* Return nonzero to cancel: the call then returns RSL_E_CANCELLED and leaves the collection as it
 * was before the call (a normal sync is rolled back; a full sync keeps the old file). */
typedef int (*rsl_progress_fn)(void *user, const rsl_progress *progress);

/* rsl_sync_out.required */
enum { RSL_SYNC_NO_CHANGES = 0, RSL_SYNC_NORMAL_DONE = 1, RSL_SYNC_FULL_REQUIRED = 2 };
typedef struct rsl_sync_out {
    int32_t required;            /* RSL_SYNC_* */
    int32_t upload_ok;           /* RSL_SYNC_FULL_REQUIRED: a full upload may replace the server's */
    int32_t download_ok;         /* RSL_SYNC_FULL_REQUIRED: a full download may replace the local */
    uint32_t host_number;
    char new_endpoint[256];      /* nonempty: the server moved this account; store and use it */
    char server_message[256];    /* the server's note to the user, if any */
} rsl_sync_out;

/* rsl_sync and rsl_full_sync flags */
#define RSL_SYNC_MEDIA 0x1u      /* also sync media (after the collection) */

/* rsl_add_note flags and *duplicate results */
#define RSL_ADD_SKIP_FIRST_FIELD_DUPLICATE 0x1u /* a note of this note type with the same first
                                                   field already exists: add nothing */
enum { RSL_DUP_NONE = 0, RSL_DUP_GUID = 1, RSL_DUP_FIRST_FIELD = 2 };

typedef struct rsl_note {
    const char *notetype;        /* note type name, e.g. "Lapis" or "Basic" */
    const char *deck;            /* deck name; made when missing */
    const char *const *fields;   /* UTF-8, in the note type's order */
    uint32_t field_count;        /* at most the note type's; the rest are empty */
    const char *guid;            /* the note's stable GUID (the interface's guid), or NULL */
    const char *tags;            /* space-separated, or NULL */
} rsl_note;

typedef struct rsl_counts {
    int64_t notes, cards, revlog, graves, decks, notetypes;
} rsl_counts;

typedef struct rsl_ctx rsl_ctx;

/* The bridge's version line: "afv_rslib <ver> (rslib 26.09.3 29bb700b)". */
const char *rsl_version(void);
int rsl_abi_version(void);

/* A context: the runtime and the TLS client. NULL on failure, with a message in err. */
rsl_ctx *rsl_new(const rsl_config *config, char *err, size_t err_len);
void rsl_free(rsl_ctx *ctx);
/* The last call's message (empty after RSL_OK). Returns the full length, like snprintf. */
size_t rsl_last_error(const rsl_ctx *ctx, char *buf, size_t len);

/* Opens (creating when missing) a collection and its media folder and media database. */
int rsl_open(rsl_ctx *ctx, const char *collection_path, const char *media_folder, const char *media_db);
int rsl_close(rsl_ctx *ctx);

/* Exchanges a user name and password for the host key (written NUL-terminated to hkey). */
int rsl_login(rsl_ctx *ctx, const char *endpoint, const char *user, const char *password,
              char *hkey, size_t hkey_len, rsl_progress_fn progress, void *user_data);

/* A normal sync. RSL_SYNC_FULL_REQUIRED is a result, not an error: ask the user which way, then
 * call rsl_full_sync. */
int rsl_sync(rsl_ctx *ctx, const rsl_auth *auth, uint32_t flags, rsl_sync_out *out,
             rsl_progress_fn progress, void *user_data);
/* A full upload (upload != 0) or download, then media with RSL_SYNC_MEDIA. */
int rsl_full_sync(rsl_ctx *ctx, const rsl_auth *auth, int upload, uint32_t flags,
                  rsl_progress_fn progress, void *user_data);
int rsl_media_sync(rsl_ctx *ctx, const rsl_auth *auth, rsl_progress_fn progress, void *user_data);

/* Adds a note (and its cards). A note whose GUID is in the collection is not added again:
 * *note_id is the existing note's and *duplicate RSL_DUP_GUID. */
int rsl_add_note(rsl_ctx *ctx, const rsl_note *note, uint32_t flags, int64_t *note_id, int32_t *duplicate);
/* Adds a file to the media folder; final_name gets the name it has there (Anki renames a
 * different file with a name in use). */
int rsl_add_media(rsl_ctx *ctx, const char *name, const void *data, size_t len, char *final_name,
                  size_t final_name_len);
int rsl_get_counts(rsl_ctx *ctx, rsl_counts *out);

/* Measurement builds only (feature heap-stats): the Rust heap's bytes in use and its peak. */
int rsl_heap_stats(uint64_t *current, uint64_t *peak);
void rsl_heap_reset_peak(void);
/* SQLite's own allocator: bytes in use and the high-water mark (reset with reset != 0). */
int rsl_sqlite_mem(int64_t *current, int64_t *highwater, int reset);
/* SQLite's soft heap limit in bytes (0: none): it frees cached pages to stay under it. */
int64_t rsl_sqlite_soft_heap_limit(int64_t bytes);

#ifdef __cplusplus
}
#endif
#endif
