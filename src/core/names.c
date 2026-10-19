#include "names.h"

#include "casefold.h"
#include "nfc_qc.h"

#include <string.h>

static int lower_name(const char *s, size_t n, size_t max)
{
    if (!n || n > max)
        return 0;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-'))
            return 0;
    }
    return 1;
}

int afv_name_client(const char *s)
{
    return lower_name(s, strlen(s), AFV_CLIENT_MAX);
}

int afv_name_id(const char *s, size_t n)
{
    return lower_name(s, n, AFV_ID_MAX);
}

/* The next code point of s (at most n bytes): its length, or 0 when it is not well formed. */
static size_t next_cp(const unsigned char *s, size_t n, unsigned long *cp)
{
    unsigned long c;
    size_t len;
    if (!n)
        return 0;
    if (s[0] < 0x80) {
        *cp = s[0];
        return 1;
    }
    if (s[0] >= 0xC2 && s[0] <= 0xDF)
        len = 2, c = s[0] & 0x1F;
    else if (s[0] >= 0xE0 && s[0] <= 0xEF)
        len = 3, c = s[0] & 0x0F;
    else if (s[0] >= 0xF0 && s[0] <= 0xF4)
        len = 4, c = s[0] & 0x07;
    else
        return 0; /* a continuation byte, an overlong two-byte lead (C0, C1), or beyond U+10FFFF */
    if (n < len)
        return 0;
    for (size_t i = 1; i < len; i++) {
        if ((s[i] & 0xC0) != 0x80)
            return 0;
        c = c << 6 | (s[i] & 0x3F);
    }
    if ((len == 3 && c < 0x800) || (len == 4 && (c < 0x10000 || c > 0x10FFFF)) || (c >= 0xD800 && c <= 0xDFFF))
        return 0; /* overlong, out of range, or a surrogate */
    *cp = c;
    return len;
}

int afv_utf8_valid(const char *s, size_t n)
{
    const unsigned char *p = (const unsigned char *)s;
    unsigned long cp;
    while (n) {
        size_t k = next_cp(p, n, &cp);
        if (!k)
            return 0;
        p += k;
        n -= k;
    }
    return 1;
}

static int ascii_lower_eq(const char *s, size_t n, const char *w)
{
    return strlen(w) == n && !memcmp(s, w, n);
}

/* A Windows device name, alone or before a dot (rslib appends "_" to it). The name is lower case. */
static int device_name(const char *s, size_t n)
{
    static const char *const names[] = {"con", "prn", "aux", "nul"};
    const char *dot = (const char *)memchr(s, '.', n);
    size_t stem = dot ? (size_t)(dot - s) : n;
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++)
        if (ascii_lower_eq(s, stem, names[i]))
            return 1;
    return stem == 4 && (!memcmp(s, "com", 3) || !memcmp(s, "lpt", 3)) && s[3] >= '1' && s[3] <= '9';
}

const char *afv_name_media_why(const char *s, size_t n)
{
    if (!n)
        return "a media file name is empty";
    if (n > AFV_MEDIA_NAME_MAX)
        return "a media file name is over 120 characters";
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-'))
            return "a media file name has a character other than a-z, 0-9, '.', '_' and '-'";
    }
    if (s[0] == '.' || s[n - 1] == '.')
        return "a media file name starts or ends with a dot";
    if (device_name(s, n))
        return "a media file name is a Windows device name";
    if (ascii_lower_eq(s, n, "thumbs.db"))
        return "a media file name is one that Anki never syncs";
    return NULL;
}

int afv_name_media(const char *s, size_t n)
{
    return afv_name_media_why(s, n) == NULL;
}

int afv_name_notetype_file(const char *s, size_t n)
{
    return n > 5 && !memcmp(s + n - 5, ".json", 5) && afv_name_media(s, n);
}

/* ---------------- note type definitions: field names as rslib takes them ---------------- */

/* One code point's full case folding (casefold.h): up to 3 code points into out, their count. */
static int fold_cp(unsigned long cp, unsigned long out[3])
{
    size_t lo = 0, hi = sizeof(afv_fold_one) / sizeof(afv_fold_one[0]);
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (afv_fold_one[mid][0] == cp) {
            out[0] = afv_fold_one[mid][1];
            return 1;
        }
        if (afv_fold_one[mid][0] < cp)
            lo = mid + 1;
        else
            hi = mid;
    }
    lo = 0;
    hi = sizeof(afv_fold_multi) / sizeof(afv_fold_multi[0]);
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (afv_fold_multi[mid][0] == cp) {
            int n = 0;
            for (int k = 1; k < 4 && afv_fold_multi[mid][k]; k++)
                out[n++] = afv_fold_multi[mid][k];
            return n;
        }
        if (afv_fold_multi[mid][0] < cp)
            lo = mid + 1;
        else
            hi = mid;
    }
    out[0] = cp;
    return 1;
}

typedef struct {
    const unsigned char *p;
    size_t left;
    unsigned long q[3];
    int n, i;
} FoldIter;

/* The next folded code point: 1, 0 at the end, -1 for invalid UTF-8. */
static int fold_next(FoldIter *it, unsigned long *out)
{
    if (it->i == it->n) {
        unsigned long cp;
        size_t k;
        if (!it->left)
            return 0;
        if (!(k = next_cp(it->p, it->left, &cp)))
            return -1;
        it->p += k;
        it->left -= k;
        it->n = fold_cp(cp, it->q);
        it->i = 0;
    }
    *out = it->q[it->i++];
    return 1;
}

int afv_name_fold_eq(const char *a, const char *b)
{
    FoldIter x, y;
    memset(&x, 0, sizeof(x));
    memset(&y, 0, sizeof(y));
    x.p = (const unsigned char *)a;
    x.left = strlen(a);
    y.p = (const unsigned char *)b;
    y.left = strlen(b);
    for (;;) {
        unsigned long u = 0, v = 0;
        int ra = fold_next(&x, &u), rb = fold_next(&y, &v);
        if (ra < 0 || rb < 0)
            return !strcmp(a, b);
        if (!ra || !rb)
            return ra == rb;
        if (u != v)
            return 0;
    }
}

/* Unicode's White_Space, as Rust's char::is_whitespace (rslib trims field names with it). */
static int uni_space(unsigned long c)
{
    return (c >= 9 && c <= 13) || c == 32 || c == 0x85 || c == 0xA0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) ||
           c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000;
}

/* A code point a string in NFC may not hold as it is (nfc_qc.h: NFC_Quick_Check No or Maybe): rslib
 * stores names and fields in NFC, which would change it, or may, by composing it with what comes
 * before (audit-afv-engine F2, F3). */
static int combining(unsigned long c)
{
    size_t lo = 0, hi = sizeof(afv_nfc_qc) / sizeof(afv_nfc_qc[0]);
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (c < afv_nfc_qc[mid][0])
            hi = mid;
        else if (c > afv_nfc_qc[mid][1])
            lo = mid + 1;
        else
            return 1;
    }
    return 0;
}

int afv_name_nfc_suspect(const char *s, size_t n)
{
    const unsigned char *p = (const unsigned char *)s;
    size_t left = n;
    while (left) {
        unsigned long cp;
        size_t k = next_cp(p, left, &cp);
        if (!k || combining(cp))
            return 1;
        p += k;
        left -= k;
    }
    return 0;
}

const char *afv_name_field_why(const char *s, size_t n)
{
    const unsigned char *p = (const unsigned char *)s;
    size_t left = n;
    unsigned long cp = 0, last = 0;
    int first = 1;
    if (!n)
        return "a field name of the note type definition is empty";
    while (left) {
        size_t k = next_cp(p, left, &cp);
        if (!k)
            return "a field name of the note type definition is not valid UTF-8";
        if (first && (cp == '#' || cp == '/' || cp == '^' || uni_space(cp)))
            return "a field name of the note type definition starts with #, /, ^ or a space (Anki would change it)";
        if (cp == ':' || cp == '{' || cp == '}' || cp == '"')
            return "a field name of the note type definition holds : { } or a quote (Anki would change it)";
        if (cp < 0x20 || cp == 0x7F)
            return "a field name of the note type definition holds a control character";
        if (combining(cp))
            return "a field name of the note type definition is not in NFC (Anki would change it)";
        first = 0;
        last = cp;
        p += k;
        left -= k;
    }
    if (uni_space(last))
        return "a field name of the note type definition ends with a space (Anki would change it)";
    return NULL;
}

const char *afv_name_notetype_why(const char *s, size_t n)
{
    const unsigned char *p = (const unsigned char *)s;
    size_t left = n;
    if (!n)
        return "the note type definition's name is empty";
    while (left) {
        unsigned long cp;
        size_t k = next_cp(p, left, &cp);
        if (!k)
            return "the note type definition's name is not valid UTF-8";
        if (cp == '"')
            return "the note type definition's name holds a quote (Anki would change it)";
        if (combining(cp))
            return "the note type definition's name is not in NFC (Anki would change it)";
        p += k;
        left -= k;
    }
    return NULL;
}

int afv_name_has_space(const char *s, size_t n)
{
    const unsigned char *p = (const unsigned char *)s;
    size_t left = n;
    while (left) {
        unsigned long cp;
        size_t k = next_cp(p, left, &cp);
        if (!k)
            return 1; /* (not UTF-8: refused too) */
        if (uni_space(cp))
            return 1;
        p += k;
        left -= k;
    }
    return 0;
}
