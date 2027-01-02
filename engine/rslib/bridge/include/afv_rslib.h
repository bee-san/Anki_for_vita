/* afv_rslib.h: Anki's own engine (rslib 26.09.3, AGPL-3.0-or-later) behind a small C ABI, version 2.
 *
 * The rslib engine of Anki for Vita (engine/rslib/, docs/engine-rslib.md; bee-san/Anki_for_vita #1).
 * Every call blocks the calling thread until it is done. One rsl_ctx is used by one thread at a
 * time; a call made on a context while another call on it runs (from a callback, or from another
 * thread) returns RSL_E_STATE and does nothing. A callback never calls the bridge: since afv_rslib
 * 0.2.3 any call made from inside one, on any context, returns RSL_E_STATE (rsl_new NULL; rsl_free
 * does nothing). The engine starts no thread of its own except
 * tokio's blocking pool (at most one thread, for DNS and a full sync's file I/O, which exits 10 s
 * after its last job).
 *
 * Secrets: the password is only passed to rsl_login and never kept; the host key (hkey) is
 * returned to the caller, who stores it, and is passed back in rsl_auth. Neither is ever written
 * to a log or into an error message (the bridge installs no log subscriber, and scrubs both from
 * every message it returns).
 *
 * TLS: https:// only (an http:// endpoint is refused unless the bridge was built with the
 * `insecure-http` feature, for host tests; a Vita build cannot have it), rustls with certificate
 * chain and host name verification against the roots compiled in (webpki-roots, Mozilla's set,
 * pinned by Cargo.lock) and/or a PEM file of extra roots (a self-hosted server's own CA: one
 * certificate), which rsl_config.extra_ca_host limits to that server's host name. No redirect is
 * followed but the 308 rslib handles itself (rsl_sync_out.new_endpoint).
 *
 * Memory: a server's reply held in memory is at most 16 MiB (RSL_E_TOO_LARGE above that); a full
 * sync and a media download stream to and from files.
 *
 * Strings are UTF-8 and NUL-terminated. Note fields are joined by 0x1F (Anki's own storage form),
 * and so are a note type's field names. */
#ifndef AFV_RSLIB_H
#define AFV_RSLIB_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 2: rsl_note.notetype_id and .created, note types (find, get, foreach, add from schema 11), notes
 * (foreach), media (status, sha1), rsl_collection_info, RSL_PROGRESS_STEP; since afv_rslib 0.2.1,
 * rsl_config.extra_ca_host, and since 0.2.2 extra_ca_pem_data/_len (fields appended:
 * rsl_config.size tells the versions apart); since 0.2.3 rsl_media_registered, rsl_tls_probe and
 * rsl_builtin_roots (calls added), RSL_E_CLOCK for a certificate's dates, RSL_E_TOO_LARGE for the
 * bridge's memory limits, one certificate in the extra roots, a filtered deck refused. */
#define RSL_ABI_VERSION 2

/* Results: 0 or a negative code. rsl_last_error() has a message without secrets. */
enum {
    RSL_OK = 0,
    RSL_E_ARG = -1,            /* a bad argument: NULL, not UTF-8, a bad URL, http:// refused, a
                                  note type definition rslib refuses, a buffer too small */
    RSL_E_STATE = -2,          /* no collection open, or one open already; or the context is busy */
    RSL_E_AUTH = -3,           /* wrong user name or password, or the hkey was refused (403) */
    RSL_E_NETWORK = -4,        /* offline, DNS, connection refused, timeout */
    RSL_E_TLS = -5,            /* the server's certificate was refused (chain, name, dates) */
    RSL_E_SERVER = -6,         /* the server's own message, or a server error (5xx) */
    RSL_E_CONFLICT = -7,       /* the server is busy with another sync of this account (409) */
    RSL_E_CLIENT_TOO_OLD = -8, /* the server wants a newer client (501) */
    RSL_E_CLOCK = -9,          /* the device's clock is too far off, or (since 0.2.3) outside the
                                  server certificate's dates: expired or not valid yet */
    RSL_E_SANITY = -10,        /* the sanity check failed: the next sync must be a full sync */
    RSL_E_TOO_LARGE = -11,     /* the collection is over the server's upload limit; or (since
                                  0.2.3) over one of the bridge's memory limits, which the message
                                  names: a server reply over 16 MiB, a zstd frame asking for a
                                  window over 8 MiB, a media file in a download over 100 MiB */
    RSL_E_CANCELLED = -12,     /* the progress callback asked to stop, or a foreach callback did */
    RSL_E_DB = -13,            /* SQLite: a damaged or unreadable collection */
    RSL_E_IO = -14,            /* the file system (a full memory card too) */
    RSL_E_NOT_FOUND = -15,     /* no such note type */
    RSL_E_INTERNAL = -99
};

/* rsl_config.flags */
#define RSL_TLS_NO_BUILTIN_ROOTS 0x1u /* trust only the roots in extra_ca_pem */

typedef struct rsl_config {
    uint32_t size;               /* sizeof(rsl_config) */
    uint32_t flags;              /* RSL_TLS_* */
    const char *extra_ca_pem;    /* a PEM file of an extra trusted root, or NULL: one certificate
                                    (since 0.2.3 a file with more is refused, RSL_E_ARG: the user
                                    is shown and confirms one) */
    uint32_t io_timeout_secs;    /* a stalled transfer fails after this; 0: rslib's 30 s */
    uint32_t sqlite_cache_kib;   /* the collection's SQLite page cache; 0: rslib's 40 MiB. It also
                                    bounds VACUUM's copy before a full upload (SQLite gives the
                                    copy the collection's cache size). The Vita: 2048 */
    uint32_t sqlite_soft_heap_kib; /* SQLite's soft heap limit (it frees clean cached pages to stay
                                    under it: the downloaded file's integrity check); 0: none.
                                    The Vita: 4096 */
    /* afv_rslib 0.2.1 (a caller built with the 0.2.0 header passes the smaller size: NULL here) */
    const char *extra_ca_host;   /* the one host name (or IP address) extra_ca_pem is trusted for,
                                    checked on every connection: any other host, such as one a
                                    server's 308 redirect names, gets only the built-in roots (none
                                    with RSL_TLS_NO_BUILTIN_ROOTS). RSL_E_ARG for an AnkiWeb name.
                                    NULL: every host (tests; the app always gives the host the user
                                    confirmed, AGENTS.md). With or without it, the extra roots never
                                    vouch for ankiweb.net or any host under it */
    /* afv_rslib 0.2.2 (a smaller size: not read) */
    const void *extra_ca_pem_data; /* the extra roots as PEM bytes, instead of the file extra_ca_pem
                                    names (give one of the two): the caller checks the bytes it
                                    read (the user's SHA-256 pin) and the bridge uses those same
                                    bytes, never a file read again later. At most 1 MiB */
    size_t extra_ca_pem_len;
} rsl_config;

typedef struct rsl_auth {
    const char *endpoint;        /* "https://host[:port]/[path/]", e.g. a self-hosted server (no
                                    user name or password in it: RSL_E_ARG) */
    const char *hkey;            /* from rsl_login */
} rsl_auth;

/* Progress. The callback runs on the calling thread: every 100 ms while a call waits on the
 * network, and at once when a long synchronous step starts (RSL_PROGRESS_STEP), so the screen can
 * name it. A step gives no callback while it runs; a cancel asked for at its start stops before it,
 * one asked for later takes effect after it. */
enum {
    RSL_PROGRESS_NONE = 0,
    RSL_PROGRESS_NORMAL = 1,     /* a normal sync: stage, local_/remote_ counts */
    RSL_PROGRESS_FULL = 2,       /* a full upload or download: transferred, total (bytes) */
    RSL_PROGRESS_MEDIA = 3,      /* media: media_ counts */
    RSL_PROGRESS_STEP = 4        /* a long synchronous step starts: stage is RSL_STEP_* */
};
enum {
    RSL_STEP_INTEGRITY = 1,      /* a full download's integrity check of the new file (before it
                                    replaces the collection) */
    RSL_STEP_OPTIMIZE = 2        /* a full upload's VACUUM, REINDEX and ANALYZE (before it sends) */
};
typedef struct rsl_progress {
    int32_t kind;                /* RSL_PROGRESS_* */
    int32_t stage;               /* normal sync: 0 connecting, 1 syncing, 2 finalizing; a step: RSL_STEP_* */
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
    const char *notetype;        /* note type name (e.g. "Basic"), used when notetype_id is 0 */
    const char *deck;            /* deck name, "::" between subdecks; made when missing */
    const char *const *fields;   /* UTF-8, in the note type's field order */
    uint32_t field_count;        /* at most the note type's; the rest are empty */
    const char *guid;            /* the note's stable GUID (the interface's guid), or NULL: a new one */
    const char *tags;            /* space-separated, or NULL */
    /* ABI 2 */
    int64_t notetype_id;         /* nonzero: the note type with this id (RSL_E_NOT_FOUND when the
                                    collection has none); 0: by name */
    int64_t created;             /* seconds UTC: the note's id (created * 1000, or the next free id)
                                    and its modification time; 0, or a time after now: now */
} rsl_note;

typedef struct rsl_counts {
    int64_t notes, cards, revlog, graves, decks, notetypes;
} rsl_counts;

typedef struct rsl_ctx rsl_ctx;

/* The bridge's version line: "afv_rslib <ver> (rslib 26.09.3 29bb700b)". */
const char *rsl_version(void);
int rsl_abi_version(void);       /* RSL_ABI_VERSION of the library linked */

/* A context: the runtime and the TLS client. NULL on failure, with a message in err. */
rsl_ctx *rsl_new(const rsl_config *config, char *err, size_t err_len);
void rsl_free(rsl_ctx *ctx);     /* closes the collection; does nothing while the context is busy */
/* The last call's message (empty after RSL_OK). Returns the full length, like snprintf. */
size_t rsl_last_error(const rsl_ctx *ctx, char *buf, size_t len);

/* Opens (creating when missing) a collection and its media folder and media database. A missing
 * collection with one full download beside it, as rslib's temporary file (a stop between the
 * Vita's remove and rename of the downloaded collection), is that download: since afv_rslib 0.2.3
 * rsl_open renames it into place, and since 0.2.4 only after SQLite's quick_check passes and it
 * has Anki's tables; a file that fails is removed (docs/engine-rslib.md, "The Vita's rename"). */
int rsl_open(rsl_ctx *ctx, const char *collection_path, const char *media_folder, const char *media_db);
int rsl_close(rsl_ctx *ctx);

/* Exchanges a user name and password for the host key (written NUL-terminated to hkey). */
int rsl_login(rsl_ctx *ctx, const char *endpoint, const char *user, const char *password,
              char *hkey, size_t hkey_len, rsl_progress_fn progress, void *user_data);

/* A normal sync. RSL_SYNC_FULL_REQUIRED is a result, not an error: ask the user which way, then
 * call rsl_full_sync. */
int rsl_sync(rsl_ctx *ctx, const rsl_auth *auth, uint32_t flags, rsl_sync_out *out,
             rsl_progress_fn progress, void *user_data);
/* A full upload (upload != 0) or download, then media with RSL_SYNC_MEDIA. It asks the server
 * first and refuses (RSL_E_ARG) a direction rslib would not offer, e.g. an empty collection over
 * the server's; RSL_E_STATE when the server needs no full sync. */
int rsl_full_sync(rsl_ctx *ctx, const rsl_auth *auth, int upload, uint32_t flags,
                  rsl_progress_fn progress, void *user_data);
int rsl_media_sync(rsl_ctx *ctx, const rsl_auth *auth, rsl_progress_fn progress, void *user_data);

/* Adds a note (and its cards) in one transaction with the deck it may make and its creation time
 * (a deck name that is a filtered deck's: RSL_E_ARG, since afv_rslib 0.2.3):
 * after a stop at any point the collection has the note with its final id, or nothing of the call
 * (since afv_rslib 0.2.1). A note whose GUID is in the collection is not added again: *note_id is
 * the existing note's and *duplicate RSL_DUP_GUID. */
int rsl_add_note(rsl_ctx *ctx, const rsl_note *note, uint32_t flags, int64_t *note_id, int32_t *duplicate);
/* Adds a file to the media folder; final_name gets the name it has there, which the note's fields
 * must use: rslib stores a name in Anki's normal form (NFC; the characters [ ] < > : " / ? * ^ \ |
 * and control characters removed; at most 120 bytes), a new file whose name has capitals under the
 * lower-case name, and a different file with a name in use under "name-<sha1>.ext". */
int rsl_add_media(rsl_ctx *ctx, const char *name, const void *data, size_t len, char *final_name,
                  size_t final_name_len);
/* (Since afv_rslib 0.2.3) rsl_add_media, and a media download, write a file to a temporary file
 * beside the media folder (never in it: its scan would take a partial file for a new one), sync it
 * and only then rename it to its name, so a stop or a full memory card at any point leaves the
 * whole file under its name, or nothing. rsl_open removes what a stop left of such a temporary
 * file. */
int rsl_get_counts(rsl_ctx *ctx, rsl_counts *out);

/* ---- ABI 2 ---- */

/* The note type with this id when id is nonzero and the collection has it, else the one named
 * name (Anki compares names without regard to case); RSL_E_NOT_FOUND when there is none. Writes
 * its id, its field names in field order joined by 0x1F (NUL-terminated; field_names may be NULL
 * with len 0; RSL_E_ARG when len is too small) and their number. */
int rsl_notetype_find(rsl_ctx *ctx, int64_t id, const char *name, int64_t *out_id, char *field_names,
                      size_t len, uint32_t *field_count);

enum { RSL_NOTETYPE_STANDARD = 0, RSL_NOTETYPE_CLOZE = 1 };
typedef struct rsl_notetype_info {
    int64_t id;
    int32_t kind;                /* RSL_NOTETYPE_* */
    uint32_t field_count;
    uint32_t template_count;     /* card types (a cloze note type has one) */
    uint32_t sort_field;         /* the sort field's index (Anki's sortf) */
    int64_t mtime_secs;
    int32_t usn;                 /* -1: added or changed here, not yet sent to the server */
} rsl_notetype_info;
/* The note type with this id; RSL_E_NOT_FOUND when there is none. */
int rsl_notetype_get(rsl_ctx *ctx, int64_t id, rsl_notetype_info *out);

/* Calls fn for every note type, in id order: its id, name and field names (joined by 0x1F). A
 * nonzero return stops it: the call then returns RSL_E_CANCELLED. fn must not call the bridge. */
typedef int (*rsl_notetype_fn)(void *user, int64_t id, const char *name, const char *field_names);
int rsl_notetypes_foreach(rsl_ctx *ctx, rsl_notetype_fn fn, void *user);

/* Adds a NEW note type from Anki's schema-11 JSON (NotetypeSchema11, as `col.models` and .apkg
 * files hold it; at most RSL_NOTETYPE_JSON_MAX bytes). It keeps the JSON's id when the collection
 * has no note type with that id, and else gets a new one; rslib appends "+" to a name in use. It
 * never changes a note type the collection has. RSL_E_ARG: not JSON, too long, or a definition
 * rslib refuses (no fields, no templates, a bad template, ...). The note type is marked for the
 * next normal sync: a new note type needs no full sync. */
#define RSL_NOTETYPE_JSON_MAX (256u * 1024u)
int rsl_notetype_add_schema11(rsl_ctx *ctx, const char *json, size_t len, int64_t *out_id);

/* Calls fn for every note of the note type notetype_id (0: of every note type), in note id order:
 * its id, GUID and fields (joined by 0x1F; flds_len bytes, NUL-terminated too). The strings are
 * valid only during the call. A nonzero return stops it: the call then returns RSL_E_CANCELLED.
 * fn must not call the bridge. Its memory does not grow with the collection (one row at a time). */
typedef int (*rsl_note_fn)(void *user, int64_t note_id, const char *guid, const char *flds, size_t flds_len);
int rsl_notes_foreach(rsl_ctx *ctx, int64_t notetype_id, rsl_note_fn fn, void *user);

/* What the media folder has under a name, as rsl_add_media would look it up (Anki's normal form of
 * the name, then its lower-case form): RSL_MEDIA_ABSENT, a file with these bytes (RSL_MEDIA_SAME),
 * or a file with other bytes (RSL_MEDIA_DIFFERENT, which the file interface rejects). RSL_E_ARG:
 * a name that is empty in its normal form. */
enum { RSL_MEDIA_ABSENT = 0, RSL_MEDIA_SAME = 1, RSL_MEDIA_DIFFERENT = 2 };
int rsl_media_status(rsl_ctx *ctx, const char *name, const void *data, size_t len, int32_t *state);
/* The SHA-1 of the file the media folder has under a name (looked up as rsl_media_status does):
 * *present 1 and sha1 written, or *present 0. */
int rsl_media_sha1(rsl_ctx *ctx, const char *name, uint8_t sha1[20], int32_t *present);

/* (Since afv_rslib 0.2.3) Whether the media database has the file a name finds (looked up as
 * rsl_media_status does; the name in Anki's normal form when the folder has none): *registered 1,
 * or 0 for a file never added through the bridge or rslib (or put in the folder after the last
 * media sync, whose scan registers it). */
int rsl_media_registered(rsl_ctx *ctx, const char *name, int32_t *registered);

/* (Since afv_rslib 0.2.3) A TLS handshake with host:port and nothing else: no HTTP request, no
 * account. The context's roots (the built-in ones, and its extra root for its extra_ca_host), the
 * host name checked, the device's clock for the dates, TLS 1.2 or 1.3; at most io_timeout_secs a
 * step. RSL_OK, or the class of the failure: RSL_E_NETWORK (no address, no connection, timeout),
 * RSL_E_TLS (the chain, the name, a handshake failure), RSL_E_CLOCK (the certificate's dates
 * against the device's clock), RSL_E_ARG. The server's certificate (the leaf) is described in out
 * even when it was refused (subject and issuer empty when none came). For the app's self-test. */
typedef struct rsl_tls_probe_out {
    int32_t tls_version;         /* 0x0303 TLS 1.2, 0x0304 TLS 1.3; 0: no handshake */
    int64_t not_before;          /* the leaf's dates, seconds UTC (0: no certificate) */
    int64_t not_after;
    int64_t now;                 /* the device's clock the check used, seconds UTC */
    char subject[256];           /* the leaf's subject, e.g. "CN=sync.example.org, O=Example" */
    char issuer[256];            /* its issuer */
} rsl_tls_probe_out;
int rsl_tls_probe(rsl_ctx *ctx, const char *host, uint16_t port, rsl_tls_probe_out *out); /* out: or NULL */

/* (Since afv_rslib 0.2.3) The roots compiled in (webpki-roots, Mozilla's set as Cargo.lock pins it):
 * their number, and a SHA-256 over them in their order: for each, its subject, its public key
 * (SubjectPublicKeyInfo) and its name constraints, each as a 4-byte big-endian length and its DER
 * (no name constraints: length 0). A build without them: 0 and the SHA-256 of nothing. Needs no
 * context; any thread. */
int rsl_builtin_roots(uint32_t *count, uint8_t sha256[32]);

/* The collection's modification time (milliseconds UTC: col.mod) and its update sequence number
 * (col.usn: the server's at the last sync). */
int rsl_collection_info(rsl_ctx *ctx, int64_t *mod_ms, int64_t *usn);

/* ---- measurement ---- */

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
