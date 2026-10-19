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

/* A code point that an NFC string never has on its own after a base it could compose with: the
 * combining marks of the decomposed forms a desktop (macOS's file names, NFD) writes for accented
 * Latin, kana with (han)dakuten and Hangul. A conservative check of NFC: a name with one is refused
 * (rslib normalize_nfc_filename would change it). */
static int decomposed_mark(unsigned long c)
{
    return (c >= 0x0300 && c <= 0x036F) ||  /* combining diacritical marks */
           (c >= 0x1AB0 && c <= 0x1AFF) || (c >= 0x1DC0 && c <= 0x1DFF) || (c >= 0x20D0 && c <= 0x20FF) ||
           (c >= 0xFE20 && c <= 0xFE2F) ||  /* combining half marks */
           c == 0x3099 || c == 0x309A ||    /* combining kana (han)dakuten */
           (c >= 0x1100 && c <= 0x11FF) || (c >= 0xA960 && c <= 0xA97F) || (c >= 0xD7B0 && c <= 0xD7FF); /* jamo */
}

/* Capitals that rslib's lower-casing retry would change (ASCII, Latin-1, Greek, Cyrillic and
 * full-width Latin: the scripts a name is written in; others are not checked). */
static int capital(unsigned long c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 0xC0 && c <= 0xDE && c != 0xD7) || (c >= 0x391 && c <= 0x3A9) ||
           (c >= 0x400 && c <= 0x42F) || (c >= 0xFF21 && c <= 0xFF3A);
}

/* Code points that are no character: noncharacters, the private planes' last two, and the planes
 * Unicode leaves unassigned (4-13). A conservative stand-in for rslib's unassigned check. */
static int unassigned(unsigned long c)
{
    return (c >= 0xFDD0 && c <= 0xFDEF) || (c & 0xFFFE) == 0xFFFE || (c >= 0x40000 && c <= 0xDFFFF);
}

static int ascii_lower_eq(const char *s, size_t n, const char *w)
{
    size_t k = strlen(w);
    if (n != k)
        return 0;
    for (size_t i = 0; i < n; i++) {
        char c = s[i] >= 'A' && s[i] <= 'Z' ? (char)(s[i] + 32) : s[i];
        if (c != w[i])
            return 0;
    }
    return 1;
}

/* A Windows device name, alone or before a dot (rslib appends "_" to it). */
static int device_name(const char *s, size_t n)
{
    static const char *const names[] = {"con", "prn", "aux", "nul"};
    const char *dot = (const char *)memchr(s, '.', n);
    size_t stem = dot ? (size_t)(dot - s) : n;
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++)
        if (ascii_lower_eq(s, stem, names[i]))
            return 1;
    if (stem == 4 && (ascii_lower_eq(s, 3, "com") || ascii_lower_eq(s, 3, "lpt")) && s[3] >= '1' && s[3] <= '9')
        return 1;
    return 0;
}

const char *afv_name_media_why(const char *s, size_t n)
{
    const unsigned char *p = (const unsigned char *)s;
    size_t left = n;
    if (!n)
        return "a media file name is empty";
    if (n > AFV_MEDIA_NAME_MAX)
        return "a media file name is over 120 bytes";
    if ((n == 1 && s[0] == '.') || (n == 2 && s[0] == '.' && s[1] == '.'))
        return "a media file name is . or ..";
    while (left) {
        unsigned long cp;
        size_t k = next_cp(p, left, &cp);
        if (!k)
            return "a media file name is not valid UTF-8";
        if (cp < 0x20 || cp == 0x7F || (cp >= 0x80 && cp <= 0x9F))
            return "a media file name holds a control character";
        if (cp == 0xA0)
            return "a media file name holds a no-break space";
        if (cp < 0x80 && strchr("[]<>:\"/?*^\\|", (int)cp))
            return "a media file name holds one of [ ] < > : \" / ? * ^ \\ |";
        if (capital(cp))
            return "a media file name is not lower case";
        if (decomposed_mark(cp))
            return "a media file name is not in NFC";
        if (unassigned(cp))
            return "a media file name holds an unassigned code point";
        p += k;
        left -= k;
    }
    if (s[n - 1] == '.' || s[n - 1] == ' ')
        return "a media file name ends in a dot or a space";
    if (device_name(s, n))
        return "a media file name is a Windows device name";
    if (ascii_lower_eq(s, n, "thumbs.db") || ascii_lower_eq(s, n, ".ds_store"))
        return "a media file name is one Anki never syncs";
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
