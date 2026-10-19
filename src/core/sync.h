/* The Anki sync protocol, client side, in C (docs/engine.md; option B of #220): sign-in
 * (/sync/hostKey), meta (with its 308 to a new endpoint), the full-sync decision exactly as rslib
 * meta.rs, a full download (version 10: the server's file as schema 11, verified, then swapped in
 * atomically), a full upload (version 11, streamed from the file), a normal sync (start,
 * applyGraves, applyChanges, chunk, applyChunk, sanityCheck2, finish in one local transaction,
 * rolled back and `abort` sent on any failure) and the media sync (media.h). Written from the
 * protocol as rslib 26.09.3 implements it (rslib/src/sync/: login.rs, version.rs, request/,
 * response.rs, http_client/, the collection/ and media/ modules): AGPL code read, not translated.
 *
 * Memory: the engine's state (AfvSync: the HTTP, TLS and zstd buffers) and a working arena, both
 * the caller's; every response is parsed as a stream (src/core/jstream.h) through zstd's decoder
 * (src/core/zstdio.h) and every request body written as one, so the memory does not grow with the
 * collection. One request at a time, on one connection kept alive between them. */
#ifndef AFV_SYNC_H
#define AFV_SYNC_H

#include <stddef.h>
#include <stdint.h>

#include "col.h"
#include "arena.h"
#include "http.h"
#include "netio.h"
#include "tls.h"
#include "zstdio.h"

#define AFV_SYNC_URL_MAX 256
#define AFV_SYNC_HKEY_MAX 128
#define AFV_SYNC_MSG_MAX 256
#define AFV_SYNC_VERSION 11        /* rslib SYNC_VERSION_11_DIRECT_POST */
#define AFV_SYNC_DOWNLOAD_VERSION 10 /* the full download's: a schema-11 file */
#define AFV_SYNC_FIELD_MAX (2u * 1024u * 1024u) /* one string of a response (a note's fields) */
#define AFV_SYNC_CHUNK 250         /* rslib CHUNK_SIZE */
#define AFV_SYNC_TIMEOUT_MS 30000  /* rslib's io_timeout default */

/* Files, for the full sync, the media and the inbox (host/fs_posix.c's POSIX ones, src/vita/fs.c's sceIo). */
typedef struct {
    void *ud;
    /* mode 'r': read; 'w': create or truncate. 0, or < 0 (AFV_E_SYNC_LOCAL). */
    int (*open)(void *ud, const char *path, int mode, void **fh);
    int (*read)(void *ud, void *fh, void *buf, size_t n);         /* > 0, 0 at the end, < 0 */
    int (*write)(void *ud, void *fh, const void *buf, size_t n);  /* 0 or < 0 (the card full: AFV_E_SYNC_LOCAL) */
    int (*close)(void *ud, void *fh, int flush);                  /* flush: to the storage first */
    int (*size)(void *ud, const char *path, uint64_t *out);       /* 0, or < 0 when it is not there */
    int (*rename)(void *ud, const char *from, const char *to);    /* 0 or < 0 (to must not exist) */
    int (*remove)(void *ud, const char *path);                    /* 0, or < 0 (absent is 0) */
    int (*sync)(void *ud, const char *dir);                       /* the directory's entries to the storage */
    /* Each entry of dir to fn (name, 1 for a directory); fn returns < 0 to stop. 0, or < 0 (a
     * directory that is not there has no entries: 0). */
    int (*list)(void *ud, const char *dir, int (*fn)(void *ctx, const char *name, int is_dir), void *ctx);
    int (*mkdir)(void *ud, const char *dir);                      /* 0 (also when it exists), or < 0 */
} AfvSyncFs;

/* What meta said, and what the sync must do (rslib ClientSyncState). */
enum { AFV_SYNC_REQ_NONE, AFV_SYNC_REQ_NORMAL, AFV_SYNC_REQ_FULL };
typedef struct {
    int required;              /* AFV_SYNC_REQ_* */
    int upload_ok, download_ok;/* with REQ_FULL (rslib meta.rs compared_to_remote) */
    int local_is_newer;
    int64_t local_usn, server_usn, server_mod, server_scm;
    int64_t server_media_usn;
    int server_empty;
    char server_message[AFV_SYNC_MSG_MAX];
} AfvSyncState;

typedef struct {
    /* set by the caller */
    char endpoint[AFV_SYNC_URL_MAX];   /* "https://host[:port]/[prefix/]" */
    char hkey[AFV_SYNC_HKEY_MAX];      /* "" before the sign-in */
    const char *client;                /* "anki-for-vita,0.1.0,vita" */
    AfvNet *net;
    const AfvSyncFs *fs;
    const br_x509_trust_anchor *anchors;
    size_t n_anchors;
    int allow_http;                    /* only a host test build sets it (AFV_SYNC_ALLOW_HTTP) */
    void *ud;                          /* the progress' and stopped's */
    void *log_ud;                      /* the log's */
    void (*log)(void *ud, const char *line);  /* never given a secret, a field or a file name */
    void (*progress)(void *ud, int stage, uint64_t done, uint64_t total);
    int (*stopped)(void *ud);
    AfvArena *a;                       /* the working arena (afv_sync_work_bytes) */
    uint8_t *tls_buf;                  /* AFV_TLS_IOBUF bytes */
    /* the engine's */
    char host[AFV_SYNC_URL_MAX], prefix[AFV_SYNC_URL_MAX];
    int port, tls;
    int connected, conn_reused;
    uint64_t last_ms;
    AfvStream raw, *stream;
    AfvTls t;
    AfvHttp http;
    AfvZstdw zw;
    AfvZstdr zr;
    AfvSink body, http_sink;
    char skey[16];
    int endpoint_changed;              /* a 308 named a new endpoint (the caller stores it) */
    char msg[AFV_SYNC_MSG_MAX];        /* the failure, one sentence for the screen */
    int last_status, last_tls_err;
    uint64_t sent_bytes, recv_bytes;   /* for the measurements */
    size_t zstd_workspace_peak;
    int requests;
} AfvSync;

/* The progress stages (the engine contract's AFV_SYNC_STAGE_*: src/core/engine.h). */
enum { AFV_SYNC_P_CONNECT, AFV_SYNC_P_SIGN_IN, AFV_SYNC_P_CHECK, AFV_SYNC_P_CARDS, AFV_SYNC_P_SYNC,
       AFV_SYNC_P_DOWNLOAD, AFV_SYNC_P_UPLOAD, AFV_SYNC_P_MEDIA, AFV_SYNC_P_INDEX };

/* The endpoint's parts (https only, unless allow_http), into s->host, port, prefix and tls. */
int afv_sync_set_endpoint(AfvSync *s, const char *url);
/* The session key of a new sync (rslib simple_session_id). */
void afv_sync_new_session(AfvSync *s);
void afv_sync_disconnect(AfvSync *s);

/* /sync/hostKey: the password is sent once, in this request, and its bytes wiped from the
 * engine's buffers afterwards; the host key into s->hkey. */
int afv_sync_login(AfvSync *s, const char *user, const char *password);
/* /sync/meta (following one 308, s->endpoint_changed) and the decision. local: the Vita's
 * collection's meta, NULL when it has none (an empty one: only a download is allowed, rslib's
 * new-collection case). */
int afv_sync_meta(AfvSync *s, const AfvColMeta *local, AfvSyncState *st);
/* The server's collection into col_path, swapped in only once it is verified
 * (afv_sync_recover finishes an interrupted swap). The collection must be closed. */
int afv_sync_full_download(AfvSync *s, const char *col_path);
/* The Vita's collection replaces the server's (rslib full_upload: before_upload, then the file).
 * Refused (AFV_E_SYNC_STATE) when st says upload_ok is 0. col stays open. */
int afv_sync_full_upload(AfvSync *s, AfvCol *col, const AfvSyncState *st);
/* The normal sync. */
int afv_sync_normal(AfvSync *s, AfvCol *col, const AfvSyncState *st);
/* An interrupted full download's files: a verified one (<col>.new) put in place, an unverified
 * one (<col>.part) removed, the old one (<col>.old) back if nothing replaced it. */
int afv_sync_recover(const AfvSyncFs *fs, const char *col_path);

/* The working arena's size the engine needs, the largest of any step (whatever the collection's
 * size): the zstd window, a response's string, the col row's rewrite. */
size_t afv_sync_work_bytes(void);

#endif
