/* The app's half of the duplicate index (afv_index.h): a client's request, a
 * field's normalisation, a note's key, the file built in a bounded block of memory
 * from notes given one at a time, the whole-file check, and its atomic publication.
 * tools/afv_index.py is the same in Python, and its file must be this one's, byte
 * for byte (tests/test_afv_index.py). The client's lookup is afv_index_lookup.c. */
#include "afv_index.h"

#include <string.h>

#include "afv_sha256.h"

#if !defined(__BYTE_ORDER__) || __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "the index's words are written as native integers: a little-endian CPU (the Vita's, the hosts')"
#endif

#define KEY_CHUNK 512u  /* keys a write: 4 KiB */
#define DIR_CHUNK 1024u /* directory words a write: 4 KiB */
#define CELLS 256u      /* a multi-pass build's ranges: the keys' top 8 bits */
#define GROW 1024u      /* keys the key array grows by */
#define TYPES 16u       /* note types whose fields the builder remembers */
#define JSON_DEPTH 64   /* containers a request may nest */

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void put64(uint8_t *p, uint64_t v)
{
    put32(p, (uint32_t)v);
    put32(p + 4, (uint32_t)(v >> 32));
}

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint64_t get64(const uint8_t *p)
{
    return get32(p) | (uint64_t)get32(p + 4) << 32;
}

static uint64_t be64(const uint8_t *d)
{
    uint64_t v = 0;
    for (int i = 0; i < 8; i++)
        v = v << 8 | d[i];
    return v;
}

static uint32_t bucket_of(uint64_t key, uint32_t bits)
{
    return ((uint32_t)(key >> 32) >> 1) >> (31 - bits);
}

static int lower(int c)
{
    return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

/* a equals b, ASCII case ignored */
static int ieq(const char *a, const char *b)
{
    for (; *a && *b; a++, b++)
        if (lower((unsigned char)*a) != lower((unsigned char)*b))
            return 0;
    return *a == *b;
}

/* SHA-256 of kind || a (|| 0x1F || b) */
static uint64_t sha_key(uint8_t kind, const void *a, size_t an, const void *b, size_t bn)
{
    AfvSha256 c;
    uint8_t d[32];
    afv_sha256_init(&c);
    afv_sha256_update(&c, &kind, 1);
    afv_sha256_update(&c, a, an);
    if (b) {
        afv_sha256_update(&c, "\x1f", 1);
        afv_sha256_update(&c, b, bn);
    }
    afv_sha256_final(&c, d);
    return be64(d);
}

/* ---------------- the request ---------------- */

/* UTF-8 as Python's strict decoder reads it: no overlong form, no surrogate, at most U+10FFFF. */
static int utf8_ok(const uint8_t *s, size_t n)
{
    size_t i = 0;
    while (i < n) {
        uint8_t c = s[i];
        size_t k;
        uint32_t cp;
        if (c < 0x80) {
            i++;
            continue;
        }
        if (c >= 0xC2 && c <= 0xDF)
            k = 1, cp = c & 0x1F;
        else if (c >= 0xE0 && c <= 0xEF)
            k = 2, cp = c & 0x0F;
        else if (c >= 0xF0 && c <= 0xF4)
            k = 3, cp = c & 0x07;
        else
            return 0;
        if (n - i <= k)
            return 0;
        for (size_t j = 1; j <= k; j++) {
            if ((s[i + j] & 0xC0) != 0x80)
                return 0;
            cp = cp << 6 | (s[i + j] & 0x3Fu);
        }
        if ((k == 2 && (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF))) || (k == 3 && (cp < 0x10000 || cp > 0x10FFFF)))
            return 0;
        i += k + 1;
    }
    return 1;
}

typedef struct {
    const uint8_t *p, *end;
} Json;

static void ws(Json *j)
{
    while (j->p < j->end && (*j->p == ' ' || *j->p == '\t' || *j->p == '\n' || *j->p == '\r'))
        j->p++;
}

static int hex4(const uint8_t *p, uint32_t *v)
{
    *v = 0;
    for (int i = 0; i < 4; i++) {
        int c = lower(p[i]);
        if (c >= '0' && c <= '9')
            *v = *v << 4 | (uint32_t)(c - '0');
        else if (c >= 'a' && c <= 'f')
            *v = *v << 4 | (uint32_t)(c - 'a' + 10);
        else
            return -1;
    }
    return 0;
}

static size_t utf8_put(uint8_t *o, uint32_t cp)
{
    if (cp < 0x80) {
        o[0] = (uint8_t)cp;
        return 1;
    }
    if (cp < 0x800) {
        o[0] = (uint8_t)(0xC0 | cp >> 6);
        o[1] = (uint8_t)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        o[0] = (uint8_t)(0xE0 | cp >> 12);
        o[1] = (uint8_t)(0x80 | (cp >> 6 & 0x3F));
        o[2] = (uint8_t)(0x80 | (cp & 0x3F));
        return 3;
    }
    o[0] = (uint8_t)(0xF0 | cp >> 18);
    o[1] = (uint8_t)(0x80 | (cp >> 12 & 0x3F));
    o[2] = (uint8_t)(0x80 | (cp >> 6 & 0x3F));
    o[3] = (uint8_t)(0x80 | (cp & 0x3F));
    return 4;
}

/* A JSON string at j->p (its '"'). With out, its text decoded into out (cap bytes and a NUL): 1, or 0
 * when it does not fit or holds a lone surrogate (an escape Python decodes but cannot encode as
 * UTF-8). Without out, only checked. -1 when it is not a string (raw control characters included). */
static int jstring(Json *j, char *out, size_t cap, size_t *len)
{
    size_t n = 0;
    int fits = 1;
    if (j->p >= j->end || *j->p != '"')
        return -1;
    for (j->p++;;) {
        uint32_t cp;
        uint8_t u[4];
        size_t k;
        if (j->p >= j->end || *j->p < 0x20)
            return -1;
        if (*j->p == '"') {
            j->p++;
            break;
        }
        if (*j->p != '\\') {
            if (out && fits) {
                if (n < cap)
                    out[n] = (char)*j->p;
                else
                    fits = 0;
            }
            n++;
            j->p++;
            continue;
        }
        if (j->end - j->p < 2)
            return -1;
        switch (j->p[1]) {
        case '"': cp = '"'; break;
        case '\\': cp = '\\'; break;
        case '/': cp = '/'; break;
        case 'b': cp = 8; break;
        case 'f': cp = 12; break;
        case 'n': cp = 10; break;
        case 'r': cp = 13; break;
        case 't': cp = 9; break;
        case 'u':
            if (j->end - j->p < 6 || hex4(j->p + 2, &cp))
                return -1;
            if (cp >= 0xD800 && cp <= 0xDBFF && j->end - j->p >= 12 && j->p[6] == '\\' && j->p[7] == 'u') {
                uint32_t lo;
                if (!hex4(j->p + 8, &lo) && lo >= 0xDC00 && lo <= 0xDFFF) {
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    j->p += 6;
                }
            }
            j->p += 4;
            if (cp >= 0xD800 && cp <= 0xDFFF) /* lone */
                fits = 0;
            break;
        default:
            return -1;
        }
        j->p += 2;
        if (cp >= 0xD800 && cp <= 0xDFFF)
            continue;
        k = utf8_put(u, cp);
        if (out && fits) {
            if (cap - (n < cap ? n : cap) >= k)
                memcpy(out + n, u, k);
            else
                fits = 0;
        }
        n += k;
    }
    if (out) {
        if (!fits || n > cap)
            return 0;
        out[n] = '\0';
    }
    if (len)
        *len = n;
    return 1;
}

/* A JSON number (RFC 8259's grammar): 1 when it is the token "1", 0 for another number, -1 for none. */
static int jnumber(Json *j)
{
    const uint8_t *s = j->p;
    if (j->p < j->end && *j->p == '-')
        j->p++;
    if (j->p >= j->end || *j->p < '0' || *j->p > '9')
        return -1;
    if (*j->p == '0')
        j->p++;
    else
        while (j->p < j->end && *j->p >= '0' && *j->p <= '9')
            j->p++;
    if (j->p < j->end && *j->p == '.') {
        if (++j->p >= j->end || *j->p < '0' || *j->p > '9')
            return -1;
        while (j->p < j->end && *j->p >= '0' && *j->p <= '9')
            j->p++;
    }
    if (j->p < j->end && (*j->p == 'e' || *j->p == 'E')) {
        if (++j->p < j->end && (*j->p == '+' || *j->p == '-'))
            j->p++;
        if (j->p >= j->end || *j->p < '0' || *j->p > '9')
            return -1;
        while (j->p < j->end && *j->p >= '0' && *j->p <= '9')
            j->p++;
    }
    return j->p - s == 1 && *s == '1';
}

static int word(Json *j, const char *w)
{
    size_t n = strlen(w);
    if ((size_t)(j->end - j->p) < n || memcmp(j->p, w, n))
        return -1;
    j->p += n;
    return 0;
}

/* Any JSON value, skipped (depth: the containers it is in). 0, or -1. */
static int jskip(Json *j, int depth)
{
    ws(j);
    if (j->p >= j->end)
        return -1;
    switch (*j->p) {
    case '"':
        return jstring(j, NULL, 0, NULL) < 0 ? -1 : 0;
    case '{':
    case '[': {
        uint8_t close = *j->p == '{' ? '}' : ']';
        if (depth >= JSON_DEPTH)
            return -1;
        j->p++;
        ws(j);
        if (j->p < j->end && *j->p == close) {
            j->p++;
            return 0;
        }
        for (;;) {
            if (close == '}') {
                ws(j);
                if (jstring(j, NULL, 0, NULL) < 0)
                    return -1;
                ws(j);
                if (j->p >= j->end || *j->p++ != ':')
                    return -1;
            }
            if (jskip(j, depth + 1) < 0)
                return -1;
            ws(j);
            if (j->p >= j->end)
                return -1;
            if (*j->p == close) {
                j->p++;
                return 0;
            }
            if (*j->p++ != ',')
                return -1;
        }
    }
    case 't': return word(j, "true");
    case 'f': return word(j, "false");
    case 'n': return word(j, "null");
    default: return jnumber(j) < 0 ? -1 : 0;
    }
}

/* A name of a request: 1-AFV_INDEX_NAME_MAX bytes (0 allowed with empty_ok), no control character. */
static int name_ok(const char *s, int empty_ok)
{
    size_t n = strlen(s);
    if (!n)
        return empty_ok;
    for (size_t i = 0; i < n; i++)
        if ((uint8_t)s[i] < 0x20 || s[i] == 0x7F)
            return 0;
    return n <= AFV_INDEX_NAME_MAX;
}

/* The value at v (a string): into out (AFV_INDEX_NAME_MAX + 1 bytes). 0, or -1. */
static int name_value(const uint8_t *v, const uint8_t *end, char *out, int empty_ok)
{
    Json j = {v, end};
    size_t n;
    if (jstring(&j, out, AFV_INDEX_NAME_MAX, &n) != 1 || strlen(out) != n)
        return -1; /* (an escaped NUL is a control character too) */
    return name_ok(out, empty_ok) ? 0 : -1;
}

int afv_index_request_parse(const char *json, size_t len, AfvIndexRequest *req)
{
    Json j = {(const uint8_t *)json, (const uint8_t *)json + len};
    const uint8_t *v = NULL, *key = NULL, *reading = NULL, *types = NULL;
    memset(req, 0, sizeof(*req));
    if (len > AFV_INDEX_REQUEST_MAX || !utf8_ok(j.p, len))
        return -1;
    ws(&j);
    if (j.p >= j.end || *j.p != '{')
        return -1;
    j.p++;
    ws(&j);
    if (j.p < j.end && *j.p == '}') {
        j.p++;
    } else {
        for (;;) {
            char name[16];
            const uint8_t **slot = NULL;
            size_t name_len = 0;
            int rc;
            ws(&j);
            rc = jstring(&j, name, sizeof(name) - 1, &name_len);
            if (rc < 0)
                return -1;
            if (rc == 1 && strlen(name) == name_len) /* (a name with an escaped NUL is another name) */
                slot = !strcmp(name, "v") ? &v : !strcmp(name, "key") ? &key : !strcmp(name, "reading") ? &reading
                       : !strcmp(name, "notetypes") ? &types : NULL;
            ws(&j);
            if (j.p >= j.end || *j.p++ != ':')
                return -1;
            ws(&j);
            if (slot)
                *slot = j.p; /* the last one counts */
            if (jskip(&j, 1) < 0)
                return -1;
            ws(&j);
            if (j.p >= j.end)
                return -1;
            if (*j.p == '}') {
                j.p++;
                break;
            }
            if (*j.p++ != ',')
                return -1;
        }
    }
    ws(&j);
    if (j.p != j.end || !v || !key)
        return -1;
    j.p = v;
    if (jnumber(&j) != 1)
        return -1;
    if (name_value(key, j.end, req->key, 0) < 0)
        return -1;
    if (reading && !(j.p = reading, word(&j, "null") == 0) && name_value(reading, j.end, req->reading, 1) < 0)
        return -1;
    if (types) {
        j.p = types;
        if (*j.p++ != '[')
            return -1;
        ws(&j);
        if (j.p < j.end && *j.p == ']')
            return 0;
        for (;;) {
            if ((unsigned)req->n_notetypes >= AFV_INDEX_NOTETYPES_MAX)
                return -1;
            ws(&j);
            if (name_value(j.p, j.end, req->notetypes[req->n_notetypes], 0) < 0)
                return -1;
            req->n_notetypes++;
            jstring(&j, NULL, 0, NULL); /* past it (checked above) */
            ws(&j);
            if (*j.p == ']')
                break;
            if (*j.p++ != ',')
                return -1;
        }
    }
    return 0;
}

static void lower_into(char *dst, const char *src)
{
    while ((*dst++ = (char)lower((unsigned char)*src++)) != '\0') {}
}

uint64_t afv_index_request_hash(const AfvIndexRequest *req)
{
    char names[AFV_INDEX_NOTETYPES_MAX][AFV_INDEX_NAME_MAX + 1], tmp[AFV_INDEX_NAME_MAX + 1];
    int n = req->n_notetypes < (int)AFV_INDEX_NOTETYPES_MAX ? req->n_notetypes : (int)AFV_INDEX_NOTETYPES_MAX;
    AfvSha256 c;
    uint8_t d[32], x = 3;
    for (int i = 0; i < n; i++) {
        lower_into(names[i], req->notetypes[i]);
        for (int k = i; k > 0 && strcmp(names[k - 1], names[k]) > 0; k--) { /* bytewise ascending */
            memcpy(tmp, names[k], sizeof(tmp));
            memcpy(names[k], names[k - 1], sizeof(tmp));
            memcpy(names[k - 1], tmp, sizeof(tmp));
        }
    }
    afv_sha256_init(&c);
    afv_sha256_update(&c, &x, 1);
    lower_into(tmp, req->key);
    afv_sha256_update(&c, tmp, strlen(tmp));
    afv_sha256_update(&c, "\x1f", 1);
    lower_into(tmp, req->reading);
    afv_sha256_update(&c, tmp, strlen(tmp));
    for (int i = 0; i < n; i++) {
        if (i && !strcmp(names[i], names[i - 1]))
            continue;
        afv_sha256_update(&c, "\x1e", 1);
        afv_sha256_update(&c, names[i], strlen(names[i]));
    }
    afv_sha256_final(&c, d);
    return be64(d);
}

int afv_index_client_ok(const char *client)
{
    size_t n = client ? strlen(client) : 0;
    if (!n || n > AFV_INDEX_CLIENT_MAX)
        return 0;
    for (size_t i = 0; i < n; i++)
        if (!((client[i] >= 'a' && client[i] <= 'z') || (client[i] >= '0' && client[i] <= '9') || client[i] == '_' ||
              client[i] == '-'))
            return 0;
    return 1;
}

/* ---------------- normalisation ---------------- */

static int is_space_cp(uint32_t cp)
{
    return cp == ' ' || cp - 9 < 5 || cp == 0xA0 || cp == 0x3000;
}

static int digit(uint8_t c, int hex)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (hex && (c | 0x20) >= 'a' && (c | 0x20) <= 'f')
        return (c | 0x20) - 'a' + 10;
    return -1;
}

/* The entity at s (s[0] == '&', n bytes): its length, with its code point in *cp, or
 * 0. Named: &nbsp; &amp; &lt; &gt; &quot; &apos; (as written: entity names are
 * case-sensitive); numeric: &# and 1-7 decimal digits, or &#x / &#X and 1-6 hex
 * digits, then ';', a scalar value from 1 to U+10FFFF (no surrogate). */
static size_t entity(const uint8_t *s, size_t n, uint32_t *cp)
{
    static const struct {
        char name[7];
        uint8_t len, cp;
    } named[] = {{"&nbsp;", 6, 0xA0}, {"&amp;", 5, '&'}, {"&lt;", 4, '<'},
                 {"&gt;", 4, '>'},    {"&quot;", 6, '"'}, {"&apos;", 6, '\''}};
    size_t i = 2, digits = 0;
    uint32_t v = 0;
    int hex, d;
    for (size_t k = 0; k < sizeof(named) / sizeof(named[0]); k++)
        if (n >= named[k].len && !memcmp(s, named[k].name, named[k].len)) {
            *cp = named[k].cp;
            return named[k].len;
        }
    if (n < 4 || s[1] != '#')
        return 0;
    hex = s[2] == 'x' || s[2] == 'X';
    i += (size_t)hex;
    for (; i < n && digits < (hex ? 6u : 7u) && (d = digit(s[i], hex)) >= 0; i++, digits++)
        v = v * (hex ? 16u : 10u) + (uint32_t)d;
    if (!digits || i >= n || s[i] != ';' || !v || v > 0x10FFFF || (v >= 0xD800 && v <= 0xDFFF))
        return 0;
    *cp = v;
    return i + 1;
}

static const uint8_t *find3(const uint8_t *s, size_t n, const char *pat)
{
    for (size_t i = 0; i + 3 <= n; i++)
        if (s[i] == (uint8_t)pat[0] && s[i + 1] == (uint8_t)pat[1] && s[i + 2] == (uint8_t)pat[2])
            return s + i;
    return NULL;
}

/* The first "</name>" in s (ASCII case ignored), or NULL. */
static const uint8_t *find_close(const uint8_t *s, size_t n, const char *name, size_t k)
{
    for (size_t i = 0; i + k + 3 <= n; i++) {
        size_t j = 0;
        if (s[i] != '<' || s[i + 1] != '/')
            continue;
        while (j < k && lower(s[i + 2 + j]) == name[j])
            j++;
        if (j == k && s[i + 2 + k] == '>')
            return s + i;
    }
    return NULL;
}

/* Pass 1, as Anki strips a field's HTML (rslib text.rs HTML, strip_html): comments
 * "<!--...-->", "<style...>...</style>" and "<script...>...</script>" with their
 * contents, then tags "<...>" removed (a '<' with no '>' after it stays); entities
 * decoded once; each whitespace character (ASCII 9-13 and 32, U+00A0, U+3000, also as
 * an entity) a space. */
static size_t pass_html(uint8_t *s, size_t n)
{
    static const char *const wrapped[] = {"style", "script"};
    size_t r = 0, w = 0, len;
    uint32_t cp;
    while (r < n) {
        uint8_t ch = s[r];
        if (ch == '<') {
            const uint8_t *end = NULL;
            if (n - r >= 4 && !memcmp(s + r, "<!--", 4) && (end = find3(s + r + 4, n - r - 4, "-->")) != NULL) {
                r = (size_t)(end - s) + 3;
                continue;
            }
            for (int k = 0; k < 2 && !end; k++) {
                size_t m = strlen(wrapped[k]), j = 0;
                const uint8_t *gt;
                while (j < m && r + 1 + j < n && lower(s[r + 1 + j]) == wrapped[k][j])
                    j++;
                if (j == m && (gt = memchr(s + r + 1 + m, '>', n - r - 1 - m)) != NULL &&
                    (end = find_close(gt + 1, (size_t)(s + n - gt - 1), wrapped[k], m)) != NULL)
                    r = (size_t)(end - s) + m + 3;
            }
            if (end)
                continue;
            if ((end = memchr(s + r + 1, '>', n - r - 1)) != NULL) {
                r = (size_t)(end - s) + 1;
                continue;
            }
            s[w++] = s[r++];
            continue;
        }
        if (ch == '&' && (len = entity(s + r, n - r, &cp)) != 0) {
            r += len;
        } else if (ch == 0xC2 && n - r >= 2 && s[r + 1] == 0xA0) {
            cp = 0xA0;
            r += 2;
        } else if (ch == 0xE3 && n - r >= 3 && s[r + 1] == 0x80 && s[r + 2] == 0x80) {
            cp = 0x3000;
            r += 3;
        } else {
            s[w++] = ch == ' ' || ch - 9u < 5u ? ' ' : ch; /* ASCII whitespace: a byte 0xA0 alone is no space */
            r++;
            continue;
        }
        if (is_space_cp(cp))
            s[w++] = ' ';
        else
            w += utf8_put(s + w, cp); /* never longer than the entity */
    }
    return w;
}

/* Pass 2: sound tags "[sound:...]" removed; each furigana group "base[text]" (the
 * text not empty: up to the first ']'; the base the output since the last space, the
 * last group or the start, not empty) made its base (kana 0) or its text (kana 1),
 * the space before the base removed with it (Anki's furigana pattern
 * " ?([^ >]+?)\[(.+?)\]", without the HTML its templates still have). */
static size_t pass_ruby(uint8_t *s, size_t n, int kana)
{
    size_t r = 0, w = 0, base = 0;
    int after_space = 0;
    while (r < n) {
        if (s[r] == '[') {
            const uint8_t *e = memchr(s + r + 1, ']', n - r - 1);
            size_t close = e ? (size_t)(e - s) : 0;
            if (e && n - r >= 7 && !memcmp(s + r, "[sound:", 7)) {
                r = close + 1;
                continue;
            }
            if (e && close > r + 1 && w > base) {
                size_t from = base - (size_t)after_space;
                if (kana) {
                    memmove(s + from, s + r + 1, close - r - 1);
                    w = from + (close - r - 1);
                } else {
                    memmove(s + from, s + base, w - base);
                    w = from + (w - base);
                }
                base = w;
                after_space = 0;
                r = close + 1;
                continue;
            }
        }
        if ((s[w++] = s[r++]) == ' ') {
            base = w;
            after_space = 1;
        }
    }
    return w;
}

/* Pass 3 (afv_index_lookup.c's feed() is the same on plain text): whitespace runs
 * one space and none at the ends, U+FF01-U+FF5E as ASCII, with kana katakana
 * (U+30A1-U+30F6, U+30FD-U+30FE) as hiragana; other bytes as they are. */
static size_t pass_fold(uint8_t *s, size_t n, int kana)
{
    size_t r = 0, w = 0;
    int space = 0;
    while (r < n) {
        uint32_t cp = s[r];
        size_t len = 1;
        if (cp == 0xC2 && n - r >= 2 && s[r + 1] == 0xA0) {
            cp = 0x3000; /* U+00A0 */
            len = 2;
        } else if ((cp & 0xF0) == 0xE0 && n - r >= 3 && (s[r + 1] & 0xC0) == 0x80 && (s[r + 2] & 0xC0) == 0x80) {
            cp = (cp & 0x0F) << 12 | (uint32_t)(s[r + 1] & 0x3F) << 6 | (s[r + 2] & 0x3Fu);
            len = 3;
        }
        r += len;
        if (cp == ' ' || cp - 9 < 5 || cp == 0x3000) {
            space = w > 0;
            continue;
        }
        if (space) {
            s[w++] = ' ';
            space = 0;
        }
        if (cp - 0xFF01 <= 0xFF5E - 0xFF01) {
            cp -= 0xFEE0;
            len = 1;
        } else if (kana && (cp - 0x30A1 <= 0x30F6 - 0x30A1 || cp - 0x30FD <= 1)) {
            cp -= 0x60;
        }
        if (len == 3) {
            s[w] = (uint8_t)(0xE0 | cp >> 12);
            s[w + 1] = (uint8_t)(0x80 | (cp >> 6 & 0x3F));
            s[w + 2] = (uint8_t)(0x80 | (cp & 0x3F));
        } else {
            s[w] = (uint8_t)cp;
        }
        w += len;
    }
    return w;
}

size_t afv_index_normalize(char *s, size_t n, int reading)
{
    uint8_t *u = (uint8_t *)s;
    n = pass_fold(u, pass_ruby(u, pass_html(u, n), reading), reading);
    s[n] = '\0';
    return n;
}

/* ---------------- a note's key ---------------- */

typedef struct {
    int64_t id;
    int key, reading; /* field positions, -1 none; key -1 also when the type is not indexed */
    int used;
} TypeSlot;

typedef struct {
    const AfvIndexRequest *req;
    char *form, *read;  /* AFV_INDEX_FIELD_MAX + 1 bytes each */
    TypeSlot *types;    /* TYPES */
    unsigned next_slot;
    uint32_t notes, keyed, too_long;
} Keyer;

static int find_field(const char *const *names, int n, const char *want)
{
    if (!want || !*want || !names)
        return -1;
    for (int i = 0; i < n; i++)
        if (names[i] && ieq(names[i], want))
            return i;
    return -1;
}

static const TypeSlot *type_of(Keyer *k, const AfvIndexNote *note)
{
    TypeSlot *t;
    int in = !k->req->n_notetypes;
    for (unsigned i = 0; i < TYPES; i++)
        if (k->types[i].used && k->types[i].id == note->notetype_id)
            return &k->types[i];
    for (int i = 0; i < k->req->n_notetypes && !in; i++)
        in = note->notetype && ieq(note->notetype, k->req->notetypes[i]);
    t = &k->types[k->next_slot++ % TYPES];
    t->id = note->notetype_id;
    t->used = 1;
    t->key = in ? find_field(note->fields, note->n_fields, k->req->key) : -1;
    t->reading = t->key >= 0 ? find_field(note->fields, note->n_fields, k->req->reading) : -1;
    return t;
}

/* Field i of flds (0x1F between them): its start and length, or NULL when the note has fewer fields. */
static const char *nth_field(const char *flds, size_t len, int i, size_t *out)
{
    const char *p = flds, *end = flds + len, *sep;
    for (; i > 0; i--) {
        if (!(sep = memchr(p, 0x1F, (size_t)(end - p))))
            return NULL;
        p = sep + 1;
    }
    sep = memchr(p, 0x1F, (size_t)(end - p));
    *out = (size_t)((sep ? sep : end) - p);
    return p;
}

/* 1 with *key; 0 for a note without one (not an indexed type, no such field, an empty form, a field
 * over AFV_INDEX_FIELD_MAX: counted in too_long). */
static int note_key(Keyer *k, const AfvIndexNote *note, uint64_t *key)
{
    const TypeSlot *t = type_of(k, note);
    const char *f, *r;
    size_t fl, rl = 0;
    if (t->key < 0 || !(f = nth_field(note->flds, note->flds_len, t->key, &fl)))
        return 0;
    if (fl > AFV_INDEX_FIELD_MAX) {
        k->too_long++;
        return 0;
    }
    memcpy(k->form, f, fl);
    if (!(fl = afv_index_normalize(k->form, fl, 0)))
        return 0;
    if (t->reading >= 0 && (r = nth_field(note->flds, note->flds_len, t->reading, &rl)) != NULL) {
        if (rl > AFV_INDEX_FIELD_MAX) {
            k->too_long++;
            return 0;
        }
        memcpy(k->read, r, rl);
        rl = afv_index_normalize(k->read, rl, 1);
    } else {
        rl = 0;
    }
    *key = sha_key(1, k->form, fl, NULL, 0);
    if (rl)
        *key = (*key & 0xFFFFFFFF00000000ull) | sha_key(2, k->form, fl, k->read, rl) >> 32;
    return 1;
}

/* ---------------- memory ---------------- */

typedef struct {
    uint8_t *base;
    size_t size, used, peak;
} Mem;

static void *take(Mem *m, size_t n)
{
    size_t off = (m->used + 7) & ~(size_t)7;
    if (n > m->size || off > m->size - n)
        return NULL;
    m->used = off + n;
    if (m->used > m->peak)
        m->peak = m->used;
    return m->base + off;
}

/* ---------------- the file ---------------- */

typedef struct {
    const AfvIndexSink *out;
    uint32_t bits, max_keys, kept, next_dir, cur, cur_n, largest, over_cap, over_bucket;
    uint64_t keys_at;
    uint32_t *dbuf, dn, dflushed;
    uint64_t *kbuf;
    uint32_t kn, kflushed;
    int err;
} Emit;

static void dir_flush(Emit *e)
{
    if (e->dn && !e->err && e->out->write(e->out->ud, AFV_INDEX_HEADER + 4ull * e->dflushed, e->dbuf, 4u * (size_t)e->dn) < 0)
        e->err = -1;
    e->dflushed += e->dn;
    e->dn = 0;
}

/* dir[next_dir..b] = the keys written so far */
static void dir_to(Emit *e, uint32_t b)
{
    while (e->next_dir <= b) {
        e->dbuf[e->dn++] = e->kept;
        e->next_dir++;
        if (e->dn == DIR_CHUNK)
            dir_flush(e);
    }
}

static void key_flush(Emit *e)
{
    if (e->kn && !e->err && e->out->write(e->out->ud, e->keys_at + 8ull * e->kflushed, e->kbuf, 8u * (size_t)e->kn) < 0)
        e->err = -1;
    e->kflushed += e->kn;
    e->kn = 0;
}

/* The next key, in ascending order: kept unless its bucket has its 64 or the file its max_keys. */
static void emit(Emit *e, uint64_t key)
{
    uint32_t b = bucket_of(key, e->bits);
    if (b != e->cur) {
        e->cur = b;
        e->cur_n = 0;
    }
    if (e->cur_n >= AFV_INDEX_MAX_BUCKET) {
        e->over_bucket++;
        return;
    }
    if (e->kept >= e->max_keys) {
        e->over_cap++;
        return;
    }
    dir_to(e, b);
    e->kbuf[e->kn++] = key;
    if (e->kn == KEY_CHUNK)
        key_flush(e);
    e->kept++;
    if (++e->cur_n > e->largest)
        e->largest = e->cur_n;
}

static void sift(uint64_t *a, size_t i, size_t n)
{
    for (;;) {
        size_t c = 2 * i + 1;
        uint64_t t;
        if (c >= n)
            return;
        if (c + 1 < n && a[c + 1] > a[c])
            c++;
        if (a[i] >= a[c])
            return;
        t = a[i];
        a[i] = a[c];
        a[c] = t;
        i = c;
    }
}

/* Heapsort: in place, O(n log n) whatever the keys. */
static void sort_keys(uint64_t *a, size_t n)
{
    for (size_t i = n / 2; i-- > 0;)
        sift(a, i, n);
    for (size_t end = n; end-- > 1;) {
        uint64_t t = a[0];
        a[0] = a[end];
        a[end] = t;
        sift(a, 0, end);
    }
}

static void emit_sorted(Emit *e, uint64_t *keys, size_t n)
{
    sort_keys(keys, n);
    for (size_t i = 0; i < n; i++)
        if (!i || keys[i] != keys[i - 1])
            emit(e, keys[i]);
}

typedef struct {
    Mem *m;
    uint64_t *keys;
    size_t held, cap; /* keys in the array, its room */
    int full;         /* the memory could not grow it */
} Held;

/* Keeps one key, growing the array (the last thing taken) while the memory has room. */
static void hold(Held *h, uint64_t key)
{
    if (h->held == h->cap && !h->full) {
        size_t end = (size_t)((uint8_t *)(h->keys + h->cap) - h->m->base), more = (h->m->size - end) / 8;
        if (more > GROW)
            more = GROW;
        if (!more || end != h->m->used) {
            h->full = 1;
        } else {
            h->cap += more;
            h->m->used = end + 8 * more;
            if (h->m->used > h->m->peak)
                h->m->peak = h->m->used;
        }
    }
    if (h->held < h->cap)
        h->keys[h->held++] = key;
}

/* One pass over the notes: every key counted (and in hist, when given), the ones whose top 8 bits are
 * in [lo, hi) held. */
static int read_pass(Keyer *k, const AfvIndexSource *src, Held *h, uint32_t *hist, uint32_t lo, uint32_t hi,
                     uint32_t *in_range)
{
    AfvIndexNote note;
    uint64_t key;
    int rc;
    k->notes = k->keyed = k->too_long = 0;
    *in_range = 0;
    while ((rc = src->next(src->ud, &note)) > 0) {
        uint32_t cell;
        k->notes++;
        if (!note.flds) {
            note.flds = "";
            note.flds_len = 0;
        }
        if (!note_key(k, &note, &key))
            continue;
        k->keyed++;
        cell = (uint32_t)(key >> 56);
        if (hist)
            hist[cell]++;
        if (cell >= lo && cell < hi) {
            (*in_range)++;
            hold(h, key);
        }
    }
    return rc < 0 ? rc : 0;
}

static void name_into(uint8_t *dst, const char *name)
{
    size_t n = name ? strlen(name) : 0;
    if (n > AFV_INDEX_NAME_FIELD - 1) {
        n = AFV_INDEX_NAME_FIELD - 1;
        while (n && ((uint8_t)name[n] & 0xC0) == 0x80) /* the cut at a character's start */
            n--;
    }
    memset(dst, 0, AFV_INDEX_NAME_FIELD);
    if (n)
        memcpy(dst, name, n);
}

static uint32_t bits_for(uint32_t keyed)
{
    uint32_t b = 0;
    while (b < AFV_INDEX_MAX_BITS && keyed > (AFV_INDEX_LOAD << b))
        b++;
    return b;
}

#define ALIGN8(n) (((n) + 7u) & ~(size_t)7u)
/* the scratch a build takes first, each part 8-byte aligned */
#define SCRATCH (2u * ALIGN8(AFV_INDEX_FIELD_MAX + 1u) + 4u * DIR_CHUNK + 8u * KEY_CHUNK + 4u * CELLS + \
                 ALIGN8(TYPES * sizeof(TypeSlot)))

size_t afv_index_min_mem(void)
{
    return SCRATCH + 8u * AFV_INDEX_MIN_HELD;
}

size_t afv_index_mem_for(uint32_t keyed)
{
    size_t held = ((size_t)keyed + GROW - 1) / GROW * GROW;
    return SCRATCH + 8u * (held > AFV_INDEX_MIN_HELD ? held : AFV_INDEX_MIN_HELD);
}

int afv_index_build(void *mem, size_t mem_size, const AfvIndexParams *p, const AfvIndexSource *src,
                    const AfvIndexSink *out, AfvIndexStats *stats)
{
    uint8_t hdr[AFV_INDEX_HEADER];
    uint32_t *hist, in_range = 0, lost = 0, passes = 1, keyed, notes, too_long;
    size_t skew = (size_t)(-(uintptr_t)mem & 7u);
    Mem m = {(uint8_t *)mem + skew, mem_size > skew ? mem_size - skew : 0, 0, 0};
    Keyer k;
    Emit e;
    Held h;
    int rc = -1, exact = 1;
    memset(&k, 0, sizeof(k));
    memset(&e, 0, sizeof(e));
    memset(&h, 0, sizeof(h));
    memset(stats, 0, sizeof(*stats));
    k.req = p->request;
    k.form = take(&m, AFV_INDEX_FIELD_MAX + 1);
    k.read = take(&m, AFV_INDEX_FIELD_MAX + 1);
    e.dbuf = take(&m, 4u * DIR_CHUNK);
    e.kbuf = take(&m, 8u * KEY_CHUNK);
    hist = take(&m, 4u * CELLS);
    k.types = take(&m, TYPES * sizeof(TypeSlot));
    h.m = &m;
    h.cap = AFV_INDEX_MIN_HELD;
    if (!p->request || !k.form || !k.read || !e.dbuf || !e.kbuf || !hist || !k.types ||
        !(h.keys = take(&m, 8u * h.cap)))
        goto done;
    memset(hist, 0, 4u * CELLS);
    memset(k.types, 0, TYPES * sizeof(TypeSlot));

    /* Pass 1: every note's key counted by its top 8 bits, and held while the memory has room. */
    if ((rc = read_pass(&k, src, &h, hist, 0, CELLS, &in_range)) < 0)
        goto done;
    notes = k.notes;
    keyed = k.keyed;
    too_long = k.too_long;
    e.out = out;
    e.bits = bits_for(keyed);
    e.max_keys = p->max_keys && p->max_keys < AFV_INDEX_MAX_KEYS ? p->max_keys : AFV_INDEX_MAX_KEYS;
    e.keys_at = AFV_INDEX_HEADER + 4ull * ((1ull << e.bits) + 1);
    e.cur = UINT32_MAX;
    if (h.held == keyed) {
        emit_sorted(&e, h.keys, h.held);
    } else if (src->rewind) {
        /* A pass per range of consecutive cells that the array holds; a cell alone over it keeps what
         * fits (not exact). */
        for (uint32_t c0 = 0, c1; c0 < CELLS && !e.err; c0 = c1) {
            uint64_t sum = hist[c0];
            for (c1 = c0 + 1; c1 < CELLS && sum + hist[c1] <= h.cap; c1++)
                sum += hist[c1];
            if (!sum)
                continue;
            h.held = 0;
            if ((rc = src->rewind(src->ud)) < 0 || (rc = read_pass(&k, src, &h, NULL, c0, c1, &in_range)) < 0)
                goto done;
            rc = -1;
            if (k.notes != notes || k.keyed != keyed || in_range != sum)
                goto done; /* the notes changed between passes */
            passes++;
            if (h.held < sum) {
                exact = 0;
                lost += (uint32_t)(sum - h.held);
            }
            emit_sorted(&e, h.keys, h.held);
        }
    } else {
        exact = 0;
        lost = keyed - (uint32_t)h.held;
        emit_sorted(&e, h.keys, h.held);
    }
    dir_to(&e, 1u << e.bits);
    dir_flush(&e);
    key_flush(&e);
    rc = -1;
    if (e.err)
        goto done;

    memset(hdr, 0, sizeof(hdr));
    memcpy(hdr, "AFVINDEX", 8);
    put32(hdr + AFV_INDEX_H_VERSION, AFV_INDEX_VERSION);
    put32(hdr + AFV_INDEX_H_SIZE, AFV_INDEX_HEADER);
    put32(hdr + AFV_INDEX_H_KEYS, e.kept);
    put32(hdr + AFV_INDEX_H_BITS, e.bits);
    put32(hdr + AFV_INDEX_H_LARGEST, e.largest);
    put32(hdr + AFV_INDEX_H_FLAGS, exact ? AFV_INDEX_F_EXACT : 0);
    put64(hdr + AFV_INDEX_H_SOURCE, p->source_mod_ms);
    put64(hdr + AFV_INDEX_H_BUILT, p->built_ms);
    put32(hdr + AFV_INDEX_H_NOTES, notes);
    put32(hdr + AFV_INDEX_H_KEYED, keyed);
    put32(hdr + AFV_INDEX_H_OVER_CAP, e.over_cap);
    put32(hdr + AFV_INDEX_H_OVER_BUCKET, e.over_bucket);
    put64(hdr + AFV_INDEX_H_REQUEST, afv_index_request_hash(p->request));
    name_into(hdr + AFV_INDEX_H_KEY_NAME, p->request->key);
    name_into(hdr + AFV_INDEX_H_READING_NAME, p->request->reading);
    put32(hdr + AFV_INDEX_H_LOST, lost);
    put32(hdr + AFV_INDEX_H_CHECK, (uint32_t)(sha_key(0, hdr, AFV_INDEX_H_CHECK, NULL, 0) >> 32));
    if (out->write(out->ud, 0, hdr, sizeof(hdr)) < 0)
        goto done;
    rc = 0;
    stats->notes = notes;
    stats->keyed = keyed;
    stats->too_long = too_long;
    stats->keys = e.kept;
    stats->over_cap = e.over_cap;
    stats->over_bucket = e.over_bucket;
    stats->lost = lost;
    stats->bits = e.bits;
    stats->largest = e.largest;
    stats->passes = passes;
    stats->exact = exact;
    stats->bytes = e.keys_at + 8ull * e.kept;
done:
    stats->mem_peak = m.peak ? m.peak + skew : 0;
    return rc;
}

/* ---------------- the whole-file check ---------------- */

/* A file's words read in order through a buffer. */
typedef struct {
    const AfvIndexFile *f;
    uint64_t off, left; /* the next word's offset; words left */
    uint8_t *buf;
    size_t cap, n, i, width; /* buf's words, those read, the next; bytes a word */
} Words;

static int next_word(Words *w, uint64_t *v)
{
    if (w->i == w->n) {
        size_t m = w->left < w->cap ? (size_t)w->left : w->cap;
        if (!m || w->f->read(w->f->ctx, w->off, w->buf, m * w->width) != 0)
            return -1;
        w->off += m * w->width;
        w->left -= m;
        w->n = m;
        w->i = 0;
    }
    *v = w->width == 4 ? get32(w->buf + 4 * w->i) : get64(w->buf + 8 * w->i);
    w->i++;
    return 0;
}

int afv_index_check(const AfvIndexFile *f, void *scratch, size_t cap, AfvIndexInfo *info)
{
    uint8_t hdr[AFV_INDEX_HEADER];
    uint32_t bits, n, buckets, largest, j = 0;
    uint64_t keys_at, d0, d1, key, prev = 0;
    Words dir, keys;
    if (cap < 64 || f->size < AFV_INDEX_HEADER || f->read(f->ctx, 0, hdr, sizeof(hdr)) != 0 ||
        memcmp(hdr, "AFVINDEX", 8) || get32(hdr + AFV_INDEX_H_VERSION) != AFV_INDEX_VERSION ||
        get32(hdr + AFV_INDEX_H_SIZE) != AFV_INDEX_HEADER ||
        get32(hdr + AFV_INDEX_H_CHECK) != (uint32_t)(sha_key(0, hdr, AFV_INDEX_H_CHECK, NULL, 0) >> 32))
        return AFV_INDEX_BAD;
    n = get32(hdr + AFV_INDEX_H_KEYS);
    bits = get32(hdr + AFV_INDEX_H_BITS);
    largest = get32(hdr + AFV_INDEX_H_LARGEST);
    if (bits > AFV_INDEX_MAX_BITS || n > AFV_INDEX_MAX_KEYS || largest > AFV_INDEX_MAX_BUCKET)
        return AFV_INDEX_BAD;
    buckets = 1u << bits;
    keys_at = AFV_INDEX_HEADER + 4ull * (buckets + 1);
    if (f->size != keys_at + 8ull * n)
        return AFV_INDEX_BAD;
    /* The directory and the keys side by side, half the scratch each: dir[0] = 0, the directory
     * ascending, no bucket over the largest, every key in the bucket the directory gives it (as the
     * lookup reads it), the keys ascending, and dir[2^B] = N. */
    dir = (Words){f, AFV_INDEX_HEADER, buckets + 1ull, scratch, cap / 16 * 8 / 4, 0, 0, 4};
    keys = (Words){f, keys_at, n, (uint8_t *)scratch + cap / 16 * 8, cap / 16, 0, 0, 8};
    if (next_word(&dir, &d0) || d0 != 0 || next_word(&dir, &d1))
        return AFV_INDEX_BAD;
    for (uint32_t i = 0; i < n; i++) {
        if (next_word(&keys, &key) || (i && key <= prev))
            return AFV_INDEX_BAD;
        while (d1 <= i) { /* bucket j has no more keys */
            if (d1 < d0 || d1 - d0 > largest || ++j > buckets - 1)
                return AFV_INDEX_BAD;
            d0 = d1;
            if (next_word(&dir, &d1))
                return AFV_INDEX_BAD;
        }
        if (d1 < d0 || d1 - d0 > largest || bucket_of(key, bits) != j)
            return AFV_INDEX_BAD;
        prev = key;
    }
    /* the buckets after the last key: empty, the last entry N */
    for (;;) {
        if (d1 < d0 || d1 - d0 > largest || d1 != n)
            return AFV_INDEX_BAD;
        if (++j == buckets)
            break;
        d0 = d1;
        if (next_word(&dir, &d1))
            return AFV_INDEX_BAD;
    }
    if (dir.left || dir.i != dir.n || keys.left || keys.i != keys.n)
        return AFV_INDEX_BAD;
    if (info) {
        memset(info, 0, sizeof(*info));
        info->keys = n;
        info->bits = bits;
        info->largest = largest;
        info->flags = get32(hdr + AFV_INDEX_H_FLAGS);
        info->notes = get32(hdr + AFV_INDEX_H_NOTES);
        info->keyed = get32(hdr + AFV_INDEX_H_KEYED);
        info->over_cap = get32(hdr + AFV_INDEX_H_OVER_CAP);
        info->over_bucket = get32(hdr + AFV_INDEX_H_OVER_BUCKET);
        info->lost = get32(hdr + AFV_INDEX_H_LOST);
        info->source_mod_ms = get64(hdr + AFV_INDEX_H_SOURCE);
        info->built_ms = get64(hdr + AFV_INDEX_H_BUILT);
        info->request_hash = get64(hdr + AFV_INDEX_H_REQUEST);
        memcpy(info->key_name, hdr + AFV_INDEX_H_KEY_NAME, AFV_INDEX_NAME_FIELD);
        memcpy(info->reading_name, hdr + AFV_INDEX_H_READING_NAME, AFV_INDEX_NAME_FIELD);
    }
    return 0;
}

/* ---------------- publishing ---------------- */

typedef struct {
    const AfvIndexFs *fs;
    int h;
} FsSink;

static int fs_sink_write(void *ud, uint64_t off, const void *p, size_t n)
{
    FsSink *s = ud;
    return s->fs->write(s->fs->ud, s->h, off, p, n);
}

/* dir "/" client suffix, into out (cap bytes): 0, or -1 when it does not fit. */
static int path_of(char *out, size_t cap, const char *dir, const char *client, const char *suffix)
{
    size_t d = strlen(dir), c = strlen(client), s = strlen(suffix);
    if (d + 1 + c + s + 1 > cap)
        return -1;
    memcpy(out, dir, d);
    out[d] = '/';
    memcpy(out + d + 1, client, c);
    memcpy(out + d + 1 + c, suffix, s + 1);
    return 0;
}

int afv_index_publish(const AfvIndexFs *fs, const char *dir, const char *client, void *mem, size_t mem_size,
                      const AfvIndexParams *p, const AfvIndexSource *src, AfvIndexStats *stats)
{
    char path[256], tmp[256], old[256];
    AfvIndexFile f;
    AfvIndexInfo info;
    FsSink sink;
    AfvIndexSink out = {&sink, fs_sink_write};
    int rc, h, had, moved = 0;
    memset(stats, 0, sizeof(*stats));
    if (!afv_index_client_ok(client) || !p->request || path_of(path, sizeof(path), dir, client, ".idx") ||
        path_of(tmp, sizeof(tmp), dir, client, ".idx.tmp") || path_of(old, sizeof(old), dir, client, ".idx.old") ||
        mem_size < afv_index_min_mem())
        return -1;
    /* an earlier publish stopped between its renames: finished (the .old goes) or undone (it comes back) */
    if ((had = fs->exists(fs->ud, old)) < 0)
        return -1;
    if (had) {
        if ((had = fs->exists(fs->ud, path)) < 0)
            return -1;
        if (had ? fs->remove(fs->ud, old) < 0 : fs->rename(fs->ud, old, path) < 0)
            return -1;
        if (fs->sync(fs->ud) < 0)
            return -1;
    }
    fs->remove(fs->ud, tmp); /* an interrupted write's (readers ignore it) */
    if ((h = fs->create(fs->ud, tmp)) < 0)
        return -1;
    sink = (FsSink){fs, h};
    rc = afv_index_build(mem, mem_size, p, src, &out, stats);
    if (!rc && fs->flush(fs->ud, h) < 0)
        rc = -1;
    if (fs->close(fs->ud, h) < 0)
        rc = -1;
    /* read back whole, as a client would find it */
    if (!rc) {
        if (fs->open_read(fs->ud, tmp, &f) < 0) {
            rc = -1;
        } else {
            rc = afv_index_check(&f, mem, 4096, &info) || f.size != stats->bytes || info.keys != stats->keys ||
                         info.request_hash != afv_index_request_hash(p->request) ? -1 : 0;
            fs->close_read(fs->ud, &f);
        }
    }
    /* the old one aside, the new one in its place */
    if (!rc && (had = fs->exists(fs->ud, path)) != 0) {
        if (had < 0 || fs->rename(fs->ud, path, old) < 0)
            rc = -1;
        else
            moved = 1;
    }
    if (!rc && fs->rename(fs->ud, tmp, path) < 0) {
        rc = -1;
        if (moved && fs->rename(fs->ud, old, path) == 0) /* back; else a reader still finds the .old */
            moved = 0;
    }
    if (rc)
        fs->remove(fs->ud, tmp);
    if (fs->sync(fs->ud) < 0)
        rc = -1;
    if (!rc && moved && (fs->remove(fs->ud, old) < 0 || fs->sync(fs->ud) < 0))
        rc = -1; /* the new index is in place; the next publish removes the .old */
    return rc;
}
