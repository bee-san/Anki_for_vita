/* Small JSON helpers over jsmn (tokens allocated from an arena). */
#ifndef AFV_JSON_H
#define AFV_JSON_H

#include <stddef.h>

#include "arena.h"

#define JSMN_HEADER
#include "jsmn.h"

typedef struct {
    const char *js;
    jsmntok_t *t;
    int n;
} AfvJson;

/* Returns 0 on success, -1 on parse error / OOM. */
int afv_json_parse(AfvArena *a, const char *js, size_t len, AfvJson *out);
/* Index of the token following token i and all of its children. */
int afv_json_skip(const AfvJson *j, int i);
/* Value token for `key` in object token obj, or -1. */
int afv_json_obj_get(const AfvJson *j, int obj, const char *key);
/* k-th element token of array arr, or -1. */
int afv_json_arr_get(const AfvJson *j, int arr, int k);
int afv_json_is_null(const AfvJson *j, int i);
int afv_json_is_type(const AfvJson *j, int i, jsmntype_t type);
/* A true/false token. Returns 0 on success. */
int afv_json_bool(const AfvJson *j, int i, int *out);
/* Parses an integral number token. Returns 0 on success. */
int afv_json_int(const AfvJson *j, int i, long *out);
/* Unescaped, NUL-terminated copy of a string token (or the raw text of a
 * primitive, like Java's toString()). */
char *afv_json_str(AfvArena *a, const AfvJson *j, int i);
/* The string elements of array arr (*n_out = 0 when it is not one; other
 * elements skipped), each once with dedup. Returns 0, or -1 on OOM. */
int afv_json_str_array(AfvArena *a, const AfvJson *j, int arr, int dedup, const char ***out, int *n_out);
/* Appends s (n bytes) as a quoted JSON string. */
int afv_json_write_stringn(AfvBuf *b, const char *s, size_t n);
int afv_json_write_string(AfvBuf *b, const char *s);

#endif
