/* Result codes of Anki for Vita. A number is never reused for another meaning, so an older
 * build's log still reads unambiguously; a new code takes the next free number. */
#ifndef AFV_ERRORS_H
#define AFV_ERRORS_H

enum {
    AFV_OK = 0,
    /* local */
    AFV_E_OOM = -1,        /* the working memory given is too small, or a fixed table is full */
    AFV_E_PARSE = -2,      /* malformed data: JSON, a package, a server reply's body */
    AFV_E_TOO_LARGE = -3,  /* over a documented cap (the message names it) */
    AFV_E_IO = -4,         /* the memory card: a read, write, rename or sync failed */
    AFV_E_CANCELLED = -5,  /* the user stopped it, or the app is closing */
    AFV_E_ARG = -6,        /* a bad argument (a programming error) */
    AFV_E_LOCAL = -7,      /* the Vita's collection is damaged or not a collection this app can use */
    /* network */
    AFV_E_NET = -10,       /* no Wi-Fi, DNS, TCP, a timeout */
    AFV_E_TLS = -11,       /* the TLS handshake failed or a certificate was refused (the message says why) */
    AFV_E_HTTP = -12,      /* a malformed or unexpected HTTP reply */
    AFV_E_PLAIN_HTTP = -13, /* an http:// server in a build without AFV_SYNC_ALLOW_HTTP */
    /* sync */
    AFV_E_AUTH = -20,      /* a wrong user name or password, or the host key is no longer valid */
    AFV_E_SERVER = -21,    /* the server refused (its message is given as it sent it) */
    AFV_E_CLOCK = -22,     /* the console's clock is off: the server's time differs too much, or a
                            * certificate is not yet valid */
    AFV_E_STATE = -23,     /* the collections disagree after a sync (the next sync must be full) */
    AFV_E_NOT_SIGNED_IN = -24,
    AFV_E_UNSAFE_FULL = -25, /* a full sync that would replace a non-empty collection with an empty one:
                              * refused (rslib sync/collection/meta.rs's upload_ok / download_ok) */
    AFV_E_PROTOCOL = -26,  /* the server speaks a sync version this app does not */
};

#endif
