/* The file interface's names (docs/interface.md, "Names"), checked before any of them becomes part
 * of a path: a client's name and a note's id ([a-z0-9_-], lower case only: names that differ only
 * in case may be one file on the memory card), and a media file's name and a note type file's:
 * 1-120 characters of [a-z0-9._-] (so that Anki 26.09.3's rslib, media/files.rs, stores it
 * unchanged), not starting or ending with a dot, not a Windows device name alone or before a dot,
 * not thumbs.db. */
#ifndef AFV_NAMES_H
#define AFV_NAMES_H

#include <stddef.h>

#define AFV_CLIENT_MAX 32
#define AFV_ID_MAX 64
#define AFV_MEDIA_NAME_MAX 120

int afv_name_client(const char *s);
int afv_name_id(const char *s, size_t n);
/* NULL: a valid media name (n bytes); else the rule it breaks, a sentence for the outbox (it never
 * holds the name). */
const char *afv_name_media_why(const char *s, size_t n);
int afv_name_media(const char *s, size_t n);
/* 1: a valid note type file name: a media name ending in ".json". */
int afv_name_notetype_file(const char *s, size_t n);
/* 1: s (n bytes) is well-formed UTF-8 (no overlong form, no surrogate, at most U+10FFFF). */
int afv_utf8_valid(const char *s, size_t n);

/* A note type definition's field names and name, checked as rslib takes them (Anki 26.09.3,
 * notetype/mod.rs prepare_for_update): it would change a name that is not NFC, holds : { } or a
 * quote (a note type name: a quote), starts with #, / or ^, or starts or ends with a space; and it
 * makes field names unique by appending "+" to one equal to an earlier one under Unicode full case
 * folding (unicase 2.6.0's UniCase). A definition the app takes therefore has none of these: NULL,
 * or the rule a name breaks. afv_name_fold_eq: equal under full case folding (casefold.h). */
const char *afv_name_field_why(const char *s, size_t n);
const char *afv_name_notetype_why(const char *s, size_t n);
int afv_name_fold_eq(const char *a, const char *b);
/* 1 when the n bytes hold Unicode white space (White_Space, as Rust's char::is_whitespace), or are not UTF-8. */
int afv_name_has_space(const char *s, size_t n);
/* 1 when the n bytes hold a code point NFC changes or may compose (nfc_qc.h), or are not UTF-8: not
 * text rslib stores as it is. */
int afv_name_nfc_suspect(const char *s, size_t n);

#endif
