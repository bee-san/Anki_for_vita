/* Streaming JSON for the Anki sync client (docs/engine.md): a pull parser over a byte source
 * that holds only a fixed input window and one string (a string longer than the caller's buffer
 * is read through and flagged truncated, never stored whole), a non-recursive grammar check with
 * a fixed depth, a raw copy of a value's exact bytes to a sink while it is parsed, and a writer
 * of JSON onto a sink. Untrusted input (the server's responses, the collection's JSON columns)
 * goes through it with memory independent of its size. */
#ifndef AFV_JSTREAM_H
#define AFV_JSTREAM_H

#include <stddef.h>
#include <stdint.h>

#define AFV_JP_DEPTH 64

/* A byte sink: write is NULL for a counter. err is sticky; bytes counts what was written. */
typedef struct AfvSink {
    int (*write)(void *ud, const void *p, size_t n); /* 0 or < 0 */
    void *ud;
    int err;
    uint64_t bytes;
} AfvSink;

int afv_sink_put(AfvSink *s, const void *p, size_t n);

/* A sink into the arena's last allocation, grown in place (16 KiB at a time) up to max bytes
 * (then AFV_E_SYNC_TOO_LARGE); nothing else may be taken from the arena while it is written. */
struct AfvArena;
typedef struct {
    AfvSink sink;
    struct AfvArena *a;
    uint8_t *data;
    size_t len, cap, max;
} AfvArenaSink;
void afv_arena_sink_init(AfvArenaSink *s, struct AfvArena *a, size_t max);
int afv_sink_puts(AfvSink *s, const char *str);
int afv_sink_i64(AfvSink *s, int64_t v);
/* n bytes as a quoted JSON string, escaped as serde_json escapes (", \, and controls). */
int afv_sink_jstr(AfvSink *s, const char *p, size_t n);

typedef enum {
    AFV_JP_ERROR = -1,
    AFV_JP_EOF = 0,
    AFV_JP_OBJ,
    AFV_JP_OBJ_END,
    AFV_JP_ARR,
    AFV_JP_ARR_END,
    AFV_JP_KEY, /* an object member's name, in str */
    AFV_JP_STR, /* in str (unescaped, NUL-terminated; trunc set when cut) */
    AFV_JP_NUM, /* its text, in str */
    AFV_JP_TRUE,
    AFV_JP_FALSE,
    AFV_JP_NULL
} AfvJpTok;

typedef struct {
    int (*read)(void *ud, void *buf, size_t cap); /* > 0 bytes, 0 at the end, < 0 an error */
    void *ud;
    uint8_t *in;
    size_t in_cap, pos, len;
    int eof;
    char *str;           /* the caller's: a string's or a number's text */
    size_t str_cap, str_len;
    int trunc;           /* the last string was longer than str_cap - 1 bytes */
    uint8_t stack[AFV_JP_DEPTH];
    int depth, state;
    int err;             /* AFV_E_PARSE, AFV_E_TOO_LARGE or the source's (sticky) */
    AfvSink *copy;       /* while set, every byte consumed is written to it */
    uint64_t offset;     /* bytes consumed */
    uint64_t tok_start;  /* the offset of the last token's first byte */
    uint64_t tok_end;    /* and after its last (a key's: its closing quote) */
} AfvJp;

/* in/in_cap: the input window; str/str_cap: the string buffer (at least 64 bytes). */
void afv_jp_init(AfvJp *p, int (*read)(void *ud, void *buf, size_t cap), void *ud, uint8_t *in, size_t in_cap,
                 char *str, size_t str_cap);
/* A parser over bytes in memory (no source). */
void afv_jp_init_mem(AfvJp *p, const void *data, size_t len, char *str, size_t str_cap);
AfvJpTok afv_jp_next(AfvJp *p);
/* Reads through the next value (the one whose first token is next; or, just after an OBJ or
 * ARR token, the rest of that container). 0 or < 0. */
int afv_jp_skip(AfvJp *p);
/* After `first` (the token afv_jp_next just gave, a value's first token): reads through the
 * rest of that value. */
int afv_jp_finish_value(AfvJp *p, AfvJpTok first);
/* Inside an array (just after its ARR token or one of its elements): 1 when another element
 * follows (the next afv_jp_next or afv_jp_copy reads it), 0 when the array ended (its ARR_END
 * consumed), < 0 on an error. */
int afv_jp_array_next(AfvJp *p);
/* Copies the next value's exact bytes to sink as it reads through it. */
int afv_jp_copy(AfvJp *p, AfvSink *sink);
/* Depth of the containers open now (0 at the top level). */
static inline int afv_jp_depth(const AfvJp *p)
{
    return p->depth;
}
/* The current NUM token as an integer: 0, or < 0 (not an integer, or out of int64's range). */
int afv_jp_int(const AfvJp *p, int64_t *out);
/* The current token is a number or a string with exactly this text. */
int afv_jp_str_is(const AfvJp *p, const char *s);

#endif
