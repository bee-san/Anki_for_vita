/* The Anki sync client's TLS (docs/engine.md): BearSSL's TLS 1.2 client over a stream
 * (src/core/netio.h), exposed as another stream. The server's chain is checked to a trust anchor
 * (src/core/tls_roots.h's compiled-in Mozilla set, plus the extra roots a self-hosted server's own
 * CA needs) at the console's time, and its name against the host's (SNI and the certificate's
 * DNS names). Only forward-secret AEAD suites are offered: ECDHE with ECDSA or RSA, AES-GCM or
 * ChaCha20-Poly1305. The caller gives the I/O buffer (AFV_TLS_IOBUF) and 32 bytes of entropy. */
#ifndef AFV_TLS_H
#define AFV_TLS_H

#include <stddef.h>
#include <stdint.h>

#include "arena.h"
#include "bearssl.h"
#include "netio.h"

#define AFV_TLS_IOBUF BR_SSL_BUFSIZE_BIDI
#define AFV_TLS_EXTRA_ROOTS_MAX 8          /* extra roots read from a PEM file */
#define AFV_TLS_PEM_MAX (64u * 1024u)      /* that file's size */

typedef struct {
    const br_x509_class *vtable; /* the leaf's dates, then br_x509_minimal (tls.c) */
    struct AfvTls *t;
} AfvTlsX509;

typedef struct AfvTls {
    br_ssl_client_context cc;
    br_x509_minimal_context xc;
    AfvTlsX509 wrap;
    br_x509_decoder_context leaf; /* the server's certificate's validity, for the error */
    int certs, leaf_ok;
    uint32_t now_days, now_secs;
    br_sslio_context ioc;
    AfvStream *raw;
    int raw_eof, raw_err;
    AfvStream stream; /* the TLS stream */
} AfvTls;

/* The handshake with host over raw. anchors: the trust anchors (afv_tls_anchors). unix_now:
 * the console's time (<= 0: unknown, refused). AFV_OK; AFV_E_TLS (untrusted, wrong name,
 * expired), AFV_E_SYNC_CLOCK (the console's time is before the certificate's), AFV_E_TLS, or raw's
 * error; *br_err: BearSSL's code. */
int afv_tls_open(AfvTls *t, AfvStream *raw, const char *host, const br_x509_trust_anchor *anchors, size_t n_anchors,
                 int64_t unix_now, const uint8_t seed[32], void *iobuf, size_t iobuf_len, int *br_err);
/* Sends close_notify (best effort). */
void afv_tls_close(AfvTls *t);
/* A short English description of a BearSSL error code, for the log and the screen. */
const char *afv_tls_error_text(int br_err);

/* The roots for afv_tls_open: the compiled-in set, and the CA certificates of a PEM file's
 * text (pem, n bytes; NULL for none), decoded into a. *count: the anchors; *extra: how many
 * came from the file. AFV_OK, AFV_E_PARSE (a PEM object that is not a certificate this can
 * use, or more than AFV_TLS_EXTRA_ROOTS_MAX), AFV_E_OOM. */
int afv_tls_anchors(AfvArena *a, const char *pem, size_t n, const br_x509_trust_anchor **anchors, size_t *count,
                    int *extra);

/* Days since 0000-01-01 and seconds in the day, as BearSSL counts time. */
void afv_tls_time(int64_t unix_secs, uint32_t *days, uint32_t *secs);

#endif
