#include "names.h"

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
        return "a media file name is thumbs.db, which Anki never syncs";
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
