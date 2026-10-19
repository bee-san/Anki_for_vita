/* What a self-hosted server's CA file holds, for the Account screen (engine.h: AfvExtraRoots), and the
 * host rule of the pin (AGENTS.md, Security). No recursion; every length checked. */
#include "roots.h"

#include <string.h>

#include "afv_sha256.h"
#include "errors.h"

int afv_host_is_ankiweb(const char *host)
{
    static const char dom[] = "ankiweb.net";
    size_t n = strlen(host), d = sizeof(dom) - 1;
    char low[300];
    if (n >= sizeof(low))
        return 0;
    for (size_t i = 0; i <= n; i++)
        low[i] = host[i] >= 'A' && host[i] <= 'Z' ? (char)(host[i] + 32) : host[i];
    while (n && low[n - 1] == '.') /* (a fully qualified "ankiweb.net.") */
        low[--n] = '\0';
    return (n == d && !memcmp(low, dom, d)) || (n > d && low[n - d - 1] == '.' && !memcmp(low + n - d, dom, d));
}

static void hex(const uint8_t *p, size_t n, char *out, int colons)
{
    static const char digits[] = "0123456789abcdef", up[] = "0123456789ABCDEF";
    size_t at = 0;
    for (size_t i = 0; i < n; i++) {
        if (colons && i)
            out[at++] = ':';
        out[at++] = (colons ? up : digits)[p[i] >> 4];
        out[at++] = (colons ? up : digits)[p[i] & 15];
    }
    out[at] = '\0';
}

void afv_roots_sha256_hex(const void *data, size_t n, char out[65])
{
    AfvSha256 c;
    uint8_t d[32];
    afv_sha256_init(&c);
    afv_sha256_update(&c, data, n);
    afv_sha256_final(&c, d);
    hex(d, 32, out, 0);
}

static int b64(int c)
{
    if (c >= 'A' && c <= 'Z')
        return c - 'A';
    if (c >= 'a' && c <= 'z')
        return c - 'a' + 26;
    if (c >= '0' && c <= '9')
        return c - '0' + 52;
    return c == '+' ? 62 : c == '/' ? 63 : -1;
}

/* The base64 body from s (n bytes) up to the next '-', into out (cap bytes): its length, or 0. */
static size_t b64_decode(const char *s, size_t n, uint8_t *out, size_t cap)
{
    uint32_t acc = 0;
    int bits = 0;
    size_t o = 0;
    for (size_t i = 0; i < n && s[i] != '-'; i++) {
        int v = b64((unsigned char)s[i]);
        if (v < 0) {
            if (s[i] == '=' || s[i] == '\r' || s[i] == '\n' || s[i] == ' ' || s[i] == '\t')
                continue;
            return 0;
        }
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (o >= cap)
                return 0;
            out[o++] = (uint8_t)(acc >> bits);
        }
    }
    return o;
}

/* A DER header at *at: its tag and length (the content follows at the new *at). 0, or -1. */
static int der(const uint8_t *p, size_t n, size_t *at, int *tag, size_t *len)
{
    size_t i = *at, l;
    if (i + 2 > n)
        return -1;
    *tag = p[i++];
    l = p[i++];
    if (l & 0x80) {
        int k = (int)(l & 0x7F);
        if (k < 1 || k > 3 || i + (size_t)k > n)
            return -1;
        l = 0;
        while (k--)
            l = (l << 8) | p[i++];
    }
    if (l > n - i)
        return -1;
    *len = l;
    *at = i;
    return 0;
}

static void put(char *out, size_t cap, size_t *at, const char *s, size_t n)
{
    for (size_t i = 0; i < n && *at + 1 < cap; i++)
        out[(*at)++] = (s[i] >= 0x20 && s[i] < 0x7F) ? s[i] : '?';
    out[*at] = '\0';
}

/* The subject of a DER certificate: "CN=..., O=..., OU=..." (those attributes, in the order they
 * come). 0, or -1 (not a certificate this reader can walk). */
static int subject_of(const uint8_t *p, size_t n, char *out, size_t cap)
{
    size_t at = 0, len, end, o = 0;
    int tag;
    out[0] = '\0';
    if (der(p, n, &at, &tag, &len) || tag != 0x30) /* Certificate */
        return -1;
    if (der(p, n, &at, &tag, &len) || tag != 0x30) /* TBSCertificate */
        return -1;
    end = at + len;
    if (der(p, end, &at, &tag, &len))
        return -1;
    if (tag == 0xA0) { /* [0] version */
        at += len;
        if (der(p, end, &at, &tag, &len))
            return -1;
    }
    if (tag != 0x02) /* serialNumber */
        return -1;
    at += len;
    for (int skip = 0; skip < 3; skip++) { /* signature, issuer, validity */
        if (der(p, end, &at, &tag, &len) || tag != 0x30)
            return -1;
        at += len;
    }
    if (der(p, end, &at, &tag, &len) || tag != 0x30) /* subject: a SEQUENCE of RDNs */
        return -1;
    end = at + len;
    while (at < end) {
        size_t set_end;
        if (der(p, end, &at, &tag, &len) || tag != 0x31)
            return -1;
        set_end = at + len;
        while (at < set_end) {
            size_t atv_end, olen, vlen;
            const uint8_t *oid;
            const char *name = NULL;
            if (der(p, set_end, &at, &tag, &len) || tag != 0x30)
                return -1;
            atv_end = at + len;
            if (der(p, atv_end, &at, &tag, &olen) || tag != 0x06)
                return -1;
            oid = p + at;
            at += olen;
            if (der(p, atv_end, &at, &tag, &vlen))
                return -1;
            if (olen == 3 && oid[0] == 0x55 && oid[1] == 0x04)
                name = oid[2] == 3 ? "CN=" : oid[2] == 10 ? "O=" : oid[2] == 11 ? "OU=" : NULL;
            if (name && (tag == 0x0C || tag == 0x13 || tag == 0x16 || tag == 0x14)) {
                if (o)
                    put(out, cap, &o, ", ", 2);
                put(out, cap, &o, name, strlen(name));
                put(out, cap, &o, (const char *)p + at, vlen);
            }
            at = atv_end;
        }
        at = set_end;
    }
    return 0;
}

int afv_roots_info(const char *pem, size_t n, AfvArena *a, AfvExtraRoots *out)
{
    static const char begin[] = "-----BEGIN CERTIFICATE-----";
    size_t mark = afv_arena_mark(a), bl = sizeof(begin) - 1;
    const char *first = NULL;
    memset(out, 0, sizeof(*out));
    afv_roots_sha256_hex(pem, n, out->file_sha256);
    for (size_t i = 0; i + bl <= n; i++)
        if (!memcmp(pem + i, begin, bl)) {
            if (!first)
                first = pem + i + bl;
            out->certs++;
            i += bl - 1;
        }
    if (first) {
        size_t rest = n - (size_t)(first - pem), dl;
        uint8_t *d = (uint8_t *)afv_arena_alloc(a, rest);
        if (!d)
            return AFV_E_OOM;
        dl = b64_decode(first, rest, d, rest);
        if (dl) {
            AfvSha256 c;
            uint8_t fp[32];
            afv_sha256_init(&c);
            afv_sha256_update(&c, d, dl);
            afv_sha256_final(&c, fp);
            hex(fp, 32, out->fingerprint, 1);
            if (subject_of(d, dl, out->subject, sizeof(out->subject)))
                memcpy(out->subject, "(not readable)", 15);
            out->present = 1;
        }
    }
    afv_arena_release(a, mark);
    return 0;
}
