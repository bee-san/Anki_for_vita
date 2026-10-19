/* Anki for Vita's result codes (the engine contract's: docs/engine.md). The numbers follow Rubi's
 * core/errors.h, where this engine began, so a log from either reads the same; they are never
 * reused. */
#ifndef AFV_ERRORS_H
#define AFV_ERRORS_H

enum {
    AFV_OK = 0,
    AFV_E_OOM = -103,            /* an arena exhausted */
    AFV_E_PARSE = -104,          /* malformed JSON or file data */
    AFV_E_TOO_LARGE = -105,      /* a value over its limit */
    AFV_E_CANCELLED = -118,      /* the user stopped it */
    AFV_E_NET = -121,            /* no Wi-Fi, DNS, TCP, socket I/O or a timeout */
    AFV_E_TLS = -122,            /* TLS: the handshake failed or the certificate was refused (why: the message) */
    AFV_E_HTTP = -123,           /* a malformed or unexpected reply (HTTP, zstd or JSON) */
    AFV_E_SYNC_AUTH = -124,      /* the user name and password, or the stored host key, refused (HTTP 403) */
    AFV_E_SYNC_SERVER = -125,    /* the server refused a step (its status or message) */
    AFV_E_SYNC_CLOCK = -126,     /* the console's clock: over 5 minutes off, or before the certificate's dates */
    AFV_E_SYNC_STATE = -127,     /* the collections disagree after a sync: the next one is a full sync */
    AFV_E_SYNC_TOO_LARGE = -128, /* over a documented cap (a note type's JSON, a note, a zstd window) */
    AFV_E_SYNC_LOCAL = -129,     /* the Vita's collection or files: an SQLite error, a damaged file, the card full */
    AFV_E_NO_ENGINE = -130,      /* this build has no sync engine (the UI's engine_none.c) */
    AFV_E_BUSY = -131,           /* the engine is running another sync, sign-in or sign-out: try when it ends */
};

#endif
