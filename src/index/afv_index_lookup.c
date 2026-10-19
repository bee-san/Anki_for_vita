/* A client's half of the duplicate index (afv_index.h): a word's keys and their
 * lookup in a client's .idx, as a client app does it (Rubi has its own copy of this
 * logic in its plugin, written from docs/duplicate-index.md). No allocation; one
 * 512-byte buffer on the stack; three reads. */
#include "afv_index.h"

#include <string.h>

#include "afv_sha256.h"

#if !defined(__BYTE_ORDER__) || __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "the index's words are read as native integers: a little-endian CPU (the Vita's, the hosts')"
#endif

#define MAGIC0 0x49564641u /* "AFVI" */
#define MAGIC1 0x5845444Eu /* "NDEX" */

static void start(AfvSha256 *c, uint8_t kind)
{
    afv_sha256_init(c);
    afv_sha256_update(c, &kind, 1);
}

/* The digest's first 8 bytes, big-endian. */
static uint64_t digest(AfvSha256 *c)
{
    uint8_t d[32];
    uint64_t v = 0;
    afv_sha256_final(c, d);
    for (int i = 0; i < 8; i++)
        v = v << 8 | d[i];
    return v;
}

/* Feeds s to the hash as afv_index_normalize gives an HTML-escaped copy of it: each
 * whitespace character (ASCII 9-13 and 32, U+00A0, U+3000) a space, runs of them one
 * and none at either end, U+FF01-U+FF5E as ASCII and, with kana, katakana
 * (U+30A1-U+30F6, U+30FD-U+30FE) as hiragana; every other byte as it is. Returns the
 * bytes fed, or -1 at an ASCII '[' (a furigana group or a sound tag, in a field). */
static int feed(AfvSha256 *c, const char *s, int kana)
{
    const uint8_t *p = (const uint8_t *)s;
    int n = 0, space = 0;
    uint8_t u[3];
    for (uint32_t cp; (cp = *p) != 0;) {
        size_t len = 1;
        if (cp == '[')
            return -1;
        /* U+00A0 is read as U+3000, the other whitespace character: a byte 0xA0 alone (the second of
         * "à", C3 A0) is not one. A 3-byte sequence is read whole; any other byte is copied alone. */
        if (cp == 0xC2 && p[1] == 0xA0) {
            cp = 0x3000;
            len = 2;
        } else if ((cp & 0xF0) == 0xE0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80) {
            cp = (cp & 0x0F) << 12 | (uint32_t)(p[1] & 0x3F) << 6 | (p[2] & 0x3Fu);
            len = 3;
        }
        p += len;
        if (cp == ' ' || cp - 9 < 5 || cp == 0x3000) {
            space = n > 0;
            continue;
        }
        if (space) {
            afv_sha256_update(c, " ", 1);
            n++;
            space = 0;
        }
        if (cp - 0xFF01 <= 0xFF5E - 0xFF01) {
            cp -= 0xFEE0;
            len = 1;
        } else if (kana && (cp - 0x30A1 <= 0x30F6 - 0x30A1 || cp - 0x30FD <= 1)) {
            cp -= 0x60;
        }
        if (len == 3) {
            u[0] = (uint8_t)(0xE0 | cp >> 12);
            u[1] = (uint8_t)(0x80 | (cp >> 6 & 0x3F));
            u[2] = (uint8_t)(0x80 | (cp & 0x3F));
        } else {
            u[0] = (uint8_t)cp;
        }
        afv_sha256_update(c, u, len);
        n += (int)len;
    }
    return n;
}

int afv_index_keys(const char *form, const char *reading, AfvIndexKeys *k)
{
    AfvSha256 c;
    k->has_pair = 0;
    start(&c, 1);
    if (!form || feed(&c, form, 0) <= 0)
        return AFV_INDEX_NOKEY;
    k->form = digest(&c);
    if (reading) {
        start(&c, 2);
        feed(&c, form, 0);
        afv_sha256_update(&c, "\x1f", 1);
        if (feed(&c, reading, 1) > 0) {
            k->pair = (k->form & 0xFFFFFFFF00000000ull) | (digest(&c) >> 32);
            k->has_pair = 1;
        }
    }
    return 0;
}

/* A key's bucket: its top `bits` bits (bits 0..16; none, bucket 0, for 0). */
static uint32_t bucket_of(uint64_t key, uint32_t bits)
{
    return ((uint32_t)(key >> 32) >> 1) >> (31 - bits);
}

int afv_index_lookup(const AfvIndexFile *f, uint64_t request_hash, const AfvIndexKeys *k)
{
    union { /* the header, then the bucket */
        uint64_t q[AFV_INDEX_MAX_BUCKET];
        uint32_t w[2 * AFV_INDEX_MAX_BUCKET];
    } u;
    uint32_t dir[2], bits, n, b, keys_at, found = 0;
    AfvSha256 c;
    if (f->size < AFV_INDEX_HEADER || f->read(f->ctx, 0, u.q, AFV_INDEX_HEADER) != 0)
        return AFV_INDEX_BAD;
    start(&c, 0);
    afv_sha256_update(&c, u.q, AFV_INDEX_H_CHECK);
    n = u.w[AFV_INDEX_H_KEYS / 4];
    bits = u.w[AFV_INDEX_H_BITS / 4];
    if (u.w[0] != MAGIC0 || u.w[1] != MAGIC1 || u.w[AFV_INDEX_H_VERSION / 4] != AFV_INDEX_VERSION ||
        u.w[AFV_INDEX_H_SIZE / 4] != AFV_INDEX_HEADER || bits > AFV_INDEX_MAX_BITS || n > AFV_INDEX_MAX_KEYS ||
        u.w[AFV_INDEX_H_LARGEST / 4] > AFV_INDEX_MAX_BUCKET ||
        (uint32_t)(digest(&c) >> 32) != u.w[AFV_INDEX_H_CHECK / 4] ||
        (request_hash && u.q[AFV_INDEX_H_REQUEST / 8] != request_hash))
        return AFV_INDEX_BAD;
    keys_at = AFV_INDEX_HEADER + 4 * ((1u << bits) + 1);
    if (f->size != keys_at + 8 * (uint64_t)n)
        return AFV_INDEX_BAD;
    b = bucket_of(k->form, bits);
    if (f->read(f->ctx, AFV_INDEX_HEADER + 4 * b, dir, sizeof(dir)) != 0 || dir[0] > dir[1] || dir[1] > n ||
        (n = dir[1] - dir[0]) > u.w[AFV_INDEX_H_LARGEST / 4])
        return AFV_INDEX_BAD;
    if (n && f->read(f->ctx, keys_at + 8 * (uint64_t)dir[0], u.q, 8 * n) != 0)
        return AFV_INDEX_BAD;
    /* The whole bucket is checked (every key in it, ascending) before it answers. */
    for (uint32_t i = 0; i < n; i++) {
        uint64_t key = u.q[i];
        if (bucket_of(key, bits) != b || (i && key <= u.q[i - 1]))
            return AFV_INDEX_BAD;
        if (k->has_pair && key == k->pair)
            found |= 2;
        else if (key == k->form)
            found |= 1;
    }
    return found & 2 ? AFV_INDEX_PAIR : (int)found;
}
