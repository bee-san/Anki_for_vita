#include "tls.h"

#include <string.h>

#include "errors.h"
#include "tls_roots.h"

#define CERT_MAX (16u * 1024u) /* one extra root's DER */

/* ---------------- the client's profile ---------------- */

/* BearSSL's br_ssl_client_init_full (ssl_client_full.c, MIT) cut to TLS 1.2 and forward-secret
 * AEAD suites: what a current server (sync.ankiweb.net offers ECDHE-ECDSA-AES256-GCM-SHA384)
 * and the official sync server's usual fronts negotiate, and less code to link. */
static void client_init(br_ssl_client_context *cc, br_x509_minimal_context *xc, const br_x509_trust_anchor *ta,
                        size_t n)
{
    static const uint16_t suites[] = {
        BR_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256, BR_TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256,
        BR_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256,       BR_TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256,
        BR_TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384,       BR_TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384,
    };
    /* the certificates' signatures may use any of SHA-1 to SHA-512 (MD5 is refused by the
     * X.509 engine anyway, and the TLS 1.2 PRF needs SHA-256 and SHA-384) */
    static const br_hash_class *const hashes[] = {
        &br_sha1_vtable, &br_sha224_vtable, &br_sha256_vtable, &br_sha384_vtable, &br_sha512_vtable,
    };
    br_ssl_client_zero(cc);
    br_ssl_engine_set_versions(&cc->eng, BR_TLS12, BR_TLS12);
    br_x509_minimal_init(xc, &br_sha256_vtable, ta, n);
    br_ssl_engine_set_suites(&cc->eng, suites, sizeof(suites) / sizeof(suites[0]));
    br_ssl_client_set_default_rsapub(cc);
    br_ssl_engine_set_default_rsavrfy(&cc->eng);
    br_ssl_engine_set_default_ecdsa(&cc->eng);
    br_x509_minimal_set_rsa(xc, br_ssl_engine_get_rsavrfy(&cc->eng));
    br_x509_minimal_set_ecdsa(xc, br_ssl_engine_get_ec(&cc->eng), br_ssl_engine_get_ecdsa(&cc->eng));
    for (size_t i = 0; i < sizeof(hashes) / sizeof(hashes[0]); i++) {
        int id = (int)((hashes[i]->desc >> BR_HASHDESC_ID_OFF) & BR_HASHDESC_ID_MASK);
        br_ssl_engine_set_hash(&cc->eng, id, hashes[i]);
        br_x509_minimal_set_hash(xc, id, hashes[i]);
    }
    br_ssl_engine_set_prf_sha256(&cc->eng, &br_tls12_sha256_prf);
    br_ssl_engine_set_prf_sha384(&cc->eng, &br_tls12_sha384_prf);
    br_ssl_engine_set_default_aes_gcm(&cc->eng);
    br_ssl_engine_set_default_chapol(&cc->eng);
}

/* ---------------- the chain: br_x509_minimal, and the leaf's dates ---------------- */

static AfvTls *of(const br_x509_class **ctx)
{
    return ((AfvTlsX509 *)(void *)ctx)->t;
}

static void w_start_chain(const br_x509_class **ctx, const char *server_name)
{
    AfvTls *t = of(ctx);
    t->certs = 0;
    t->leaf_ok = 0;
    t->xc.vtable->start_chain(&t->xc.vtable, server_name);
}

static void w_start_cert(const br_x509_class **ctx, uint32_t length)
{
    AfvTls *t = of(ctx);
    if (t->certs == 0)
        br_x509_decoder_init(&t->leaf, NULL, NULL);
    t->xc.vtable->start_cert(&t->xc.vtable, length);
}

static void w_append(const br_x509_class **ctx, const unsigned char *buf, size_t len)
{
    AfvTls *t = of(ctx);
    if (t->certs == 0)
        br_x509_decoder_push(&t->leaf, buf, len);
    t->xc.vtable->append(&t->xc.vtable, buf, len);
}

static void w_end_cert(const br_x509_class **ctx)
{
    AfvTls *t = of(ctx);
    if (t->certs++ == 0)
        t->leaf_ok = br_x509_decoder_last_error(&t->leaf) == 0;
    t->xc.vtable->end_cert(&t->xc.vtable);
}

static unsigned w_end_chain(const br_x509_class **ctx)
{
    AfvTls *t = of(ctx);
    return t->xc.vtable->end_chain(&t->xc.vtable);
}

static const br_x509_pkey *w_get_pkey(const br_x509_class *const *ctx, unsigned *usages)
{
    AfvTls *t = ((const AfvTlsX509 *)(const void *)ctx)->t;
    return t->xc.vtable->get_pkey(&t->xc.vtable, usages);
}

static const br_x509_class wrap_vtable = {
    sizeof(AfvTlsX509), w_start_chain, w_start_cert, w_append, w_end_cert, w_end_chain, w_get_pkey,
};

/* ---------------- the stream ---------------- */

static int low_read(void *ctx, unsigned char *buf, size_t len)
{
    AfvTls *t = (AfvTls *)ctx;
    int n = t->raw->recv(t->raw->ctx, buf, len);
    if (n == 0)
        t->raw_eof = 1;
    else if (n < 0)
        t->raw_err = n;
    return n > 0 ? n : -1; /* BearSSL: -1 on an error or the end */
}

static int low_write(void *ctx, const unsigned char *buf, size_t len)
{
    AfvTls *t = (AfvTls *)ctx;
    int n = t->raw->send(t->raw->ctx, buf, len);
    if (n <= 0)
        t->raw_err = n < 0 ? n : AFV_E_NET;
    return n > 0 ? n : -1;
}

/* The error of a failed engine call: the socket's own, or AFV_E_TLS. */
static int engine_error(AfvTls *t)
{
    if (t->raw_err)
        return t->raw_err;
    return AFV_E_TLS;
}

static int tls_send(void *ctx, const void *p, size_t n)
{
    AfvTls *t = (AfvTls *)ctx;
    if (br_sslio_write_all(&t->ioc, p, n) < 0)
        return engine_error(t);
    return n > 0x40000000u ? 0x40000000 : (int)n;
}

static int tls_recv(void *ctx, void *p, size_t n)
{
    AfvTls *t = (AfvTls *)ctx;
    int r;
    /* the request is on the wire before the reply is waited for */
    if (br_sslio_flush(&t->ioc) < 0)
        return engine_error(t);
    r = br_sslio_read(&t->ioc, p, n);
    if (r < 0) {
        /* close_notify is the only orderly end; a TCP end without it may cut data short: an
         * error (the HTTP layer reads framed bodies and stops at their end before that) */
        if (br_ssl_engine_current_state(&t->cc.eng) == BR_SSL_CLOSED &&
            br_ssl_engine_last_error(&t->cc.eng) == BR_ERR_OK)
            return 0;
        return t->raw_err ? t->raw_err : AFV_E_TLS;
    }
    return r;
}

void afv_tls_time(int64_t unix_secs, uint32_t *days, uint32_t *secs)
{
    /* 1970-01-01 is day 719528 counted from 0000-01-01 (proleptic Gregorian) */
    *days = (uint32_t)(unix_secs / 86400) + 719528u;
    *secs = (uint32_t)(unix_secs % 86400);
}

/* The certificate error of a failed handshake: the console's clock before the server's
 * certificate (AFV_E_SYNC_CLOCK: "check the date"), else the certificate (AFV_E_TLS). */
static int cert_error(AfvTls *t, int err)
{
    if (err == BR_ERR_X509_EXPIRED && t->leaf_ok) {
        uint32_t d = t->leaf.notbefore_days, s = t->leaf.notbefore_seconds;
        if (t->now_days < d || (t->now_days == d && t->now_secs < s))
            return AFV_E_SYNC_CLOCK;
    }
    return AFV_E_TLS;
}

int afv_tls_open(AfvTls *t, AfvStream *raw, const char *host, const br_x509_trust_anchor *anchors, size_t n_anchors,
                 int64_t unix_now, const uint8_t seed[32], void *iobuf, size_t iobuf_len, int *br_err)
{
    int err;
    memset(t, 0, sizeof(*t));
    *br_err = 0;
    t->raw = raw;
    if (unix_now <= 0)
        return AFV_E_SYNC_CLOCK;
    if (iobuf_len < BR_SSL_BUFSIZE_MONO)
        return AFV_E_OOM;
    client_init(&t->cc, &t->xc, anchors, n_anchors);
    afv_tls_time(unix_now, &t->now_days, &t->now_secs);
    br_x509_minimal_set_time(&t->xc, t->now_days, t->now_secs);
    t->wrap.vtable = &wrap_vtable;
    t->wrap.t = t;
    br_ssl_engine_set_x509(&t->cc.eng, &t->wrap.vtable);
    br_ssl_engine_set_buffer(&t->cc.eng, iobuf, iobuf_len, iobuf_len >= BR_SSL_BUFSIZE_BIDI);
    br_ssl_engine_inject_entropy(&t->cc.eng, seed, 32);
    if (!br_ssl_client_reset(&t->cc, host, 0)) {
        *br_err = br_ssl_engine_last_error(&t->cc.eng);
        return AFV_E_TLS;
    }
    br_sslio_init(&t->ioc, &t->cc.eng, low_read, t, low_write, t);
    /* the handshake now, so that its errors are this call's */
    if (br_sslio_flush(&t->ioc) < 0 || br_ssl_engine_current_state(&t->cc.eng) == BR_SSL_CLOSED) {
        err = br_ssl_engine_last_error(&t->cc.eng);
        *br_err = err;
        if (err >= BR_ERR_X509_OK && err < BR_ERR_X509_OK + 32 && err != BR_ERR_X509_OK)
            return cert_error(t, err);
        return t->raw_err && err == BR_ERR_IO ? t->raw_err : AFV_E_TLS;
    }
    t->stream.ctx = t;
    t->stream.send = tls_send;
    t->stream.recv = tls_recv;
    return AFV_OK;
}

void afv_tls_close(AfvTls *t)
{
    if (br_ssl_engine_current_state(&t->cc.eng) != BR_SSL_CLOSED && !t->raw_err)
        br_sslio_close(&t->ioc);
}

const char *afv_tls_error_text(int e)
{
    switch (e) {
    case BR_ERR_OK: return "no error";
    case BR_ERR_BAD_VERSION: case BR_ERR_UNSUPPORTED_VERSION: return "the server offers no TLS 1.2";
    case BR_ERR_BAD_CIPHER_SUITE: return "the server chose a cipher suite not offered";
    case BR_ERR_IO: return "the connection failed during the handshake";
    case BR_ERR_X509_EXPIRED: return "the certificate is expired or not yet valid (check the date and time)";
    case BR_ERR_X509_BAD_SERVER_NAME: return "the certificate is for another host";
    case BR_ERR_X509_NOT_TRUSTED: return "the certificate is not signed by a trusted root";
    case BR_ERR_X509_NOT_CA: return "an intermediate certificate is not a CA";
    case BR_ERR_X509_BAD_SIGNATURE: return "a certificate's signature is invalid";
    case BR_ERR_X509_WEAK_PUBLIC_KEY: return "a certificate's key is too weak";
    case BR_ERR_X509_FORBIDDEN_KEY_USAGE: return "the certificate's key usage forbids TLS";
    case BR_ERR_X509_CRITICAL_EXTENSION: return "a certificate has an unknown critical extension";
    case BR_ERR_X509_TIME_UNKNOWN: return "the console's time is unknown";
    default:
        if (e >= BR_ERR_SEND_FATAL_ALERT)
            return "the TLS connection ended with an alert";
        if (e >= BR_ERR_X509_OK)
            return "the server's certificate chain is malformed or unsupported";
        return "TLS protocol error";
    }
}

/* ---------------- the roots: compiled in, and a PEM file's ---------------- */

typedef struct {
    AfvArena *a;
    uint8_t *der;
    size_t len, cap;
    int over;
} Der;

static void der_push(void *ctx, const void *src, size_t n)
{
    Der *d = (Der *)ctx;
    if (d->len + n > d->cap) {
        d->over = 1;
        return;
    }
    memcpy(d->der + d->len, src, n);
    d->len += n;
}

typedef struct {
    uint8_t buf[1024];
    size_t len;
    int over;
} Dn;

static void dn_push(void *ctx, const void *src, size_t n)
{
    Dn *d = (Dn *)ctx;
    if (d->len + n > sizeof(d->buf)) {
        d->over = 1;
        return;
    }
    memcpy(d->buf + d->len, src, n);
    d->len += n;
}

static uint8_t *dup(AfvArena *a, const void *p, size_t n)
{
    uint8_t *q = (uint8_t *)afv_arena_alloc(a, n ? n : 1);
    if (q && n)
        memcpy(q, p, n);
    return q;
}

/* One certificate's DER into a trust anchor (its subject, its key, CA or not, as brssl ta). */
static int to_anchor(AfvArena *a, Dn *dn, const uint8_t *der, size_t len, br_x509_trust_anchor *ta)
{
    br_x509_decoder_context dc;
    const br_x509_pkey *pk;
    dn->len = 0;
    dn->over = 0;
    br_x509_decoder_init(&dc, dn_push, dn);
    br_x509_decoder_push(&dc, der, len);
    pk = br_x509_decoder_get_pkey(&dc);
    if (!pk || dn->over || br_x509_decoder_last_error(&dc))
        return AFV_E_PARSE;
    memset(ta, 0, sizeof(*ta));
    if (!(ta->dn.data = dup(a, dn->buf, dn->len)))
        return AFV_E_OOM;
    ta->dn.len = dn->len;
    ta->flags = br_x509_decoder_isCA(&dc) ? BR_X509_TA_CA : 0;
    ta->pkey.key_type = pk->key_type;
    if (pk->key_type == BR_KEYTYPE_RSA) {
        ta->pkey.key.rsa.n = dup(a, pk->key.rsa.n, pk->key.rsa.nlen);
        ta->pkey.key.rsa.nlen = pk->key.rsa.nlen;
        ta->pkey.key.rsa.e = dup(a, pk->key.rsa.e, pk->key.rsa.elen);
        ta->pkey.key.rsa.elen = pk->key.rsa.elen;
        if (!ta->pkey.key.rsa.n || !ta->pkey.key.rsa.e)
            return AFV_E_OOM;
    } else if (pk->key_type == BR_KEYTYPE_EC) {
        ta->pkey.key.ec.curve = pk->key.ec.curve;
        ta->pkey.key.ec.q = dup(a, pk->key.ec.q, pk->key.ec.qlen);
        ta->pkey.key.ec.qlen = pk->key.ec.qlen;
        if (!ta->pkey.key.ec.q)
            return AFV_E_OOM;
    } else {
        return AFV_E_PARSE;
    }
    return 0;
}

int afv_tls_anchors(AfvArena *a, const char *pem, size_t n, const br_x509_trust_anchor **anchors, size_t *count,
                    int *extra)
{
    br_x509_trust_anchor *all;
    br_pem_decoder_context pc;
    Der d;
    Dn *dn;
    size_t at = 0;
    int found = 0, in_cert = 0, rc = 0;
    *extra = 0;
    if (!pem || !n) {
        *anchors = afv_tls_roots;
        *count = afv_tls_roots_num;
        return 0;
    }
    if (n > AFV_TLS_PEM_MAX)
        return AFV_E_PARSE;
    all = (br_x509_trust_anchor *)afv_arena_alloc(a, sizeof(*all) * (afv_tls_roots_num + AFV_TLS_EXTRA_ROOTS_MAX));
    d.a = a;
    d.cap = CERT_MAX;
    d.der = (uint8_t *)afv_arena_alloc(a, CERT_MAX);
    dn = (Dn *)afv_arena_alloc(a, sizeof(*dn));
    if (!all || !d.der || !dn)
        return AFV_E_OOM;
    memcpy(all, afv_tls_roots, sizeof(*all) * afv_tls_roots_num);
    br_pem_decoder_init(&pc);
    while (at < n && !rc) {
        at += br_pem_decoder_push(&pc, pem + at, n - at);
        switch (br_pem_decoder_event(&pc)) {
        case BR_PEM_BEGIN_OBJ:
            in_cert = !strcmp(br_pem_decoder_name(&pc), "CERTIFICATE") ||
                      !strcmp(br_pem_decoder_name(&pc), "X509 CERTIFICATE");
            d.len = 0;
            d.over = 0;
            br_pem_decoder_setdest(&pc, in_cert ? der_push : NULL, &d);
            if (!in_cert)
                rc = AFV_E_PARSE; /* a key or anything else in a roots file is a mistake */
            break;
        case BR_PEM_END_OBJ:
            if (in_cert) {
                if (d.over || found >= AFV_TLS_EXTRA_ROOTS_MAX)
                    rc = AFV_E_PARSE;
                else if (!(rc = to_anchor(a, dn, d.der, d.len, &all[afv_tls_roots_num + (size_t)found])))
                    found++;
            }
            in_cert = 0;
            break;
        case BR_PEM_ERROR:
            rc = AFV_E_PARSE;
            break;
        default:
            break;
        }
    }
    if (!rc && in_cert)
        rc = AFV_E_PARSE; /* the file ends inside a certificate */
    if (rc)
        return rc;
    *anchors = all;
    *count = afv_tls_roots_num + (size_t)found;
    *extra = found;
    return 0;
}
