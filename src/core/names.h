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

#endif
