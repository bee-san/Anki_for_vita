/* Bump allocator. The core never calls malloc: every buffer comes from a
 * caller-provided arena that is reset once per request. */
#ifndef AFV_ARENA_H
#define AFV_ARENA_H

#include <stddef.h>
#include <stdint.h>

typedef struct AfvArena {
    uint8_t *base;
    size_t size;
    size_t used;
    size_t peak;
} AfvArena;

void afv_arena_init(AfvArena *a, void *mem, size_t size);
void afv_arena_reset(AfvArena *a);

/* 8-byte aligned; returns NULL when the arena is exhausted. */
void *afv_arena_alloc(AfvArena *a, size_t n);
void *afv_arena_zalloc(AfvArena *a, size_t n);
char *afv_arena_strndup(AfvArena *a, const char *s, size_t n);

/* Grow the most recent allocation in place (used by append buffers). */
int afv_arena_extend_last(AfvArena *a, void *p, size_t old_n, size_t new_n);

static inline size_t afv_arena_mark(const AfvArena *a) { return a->used; }
static inline void afv_arena_release(AfvArena *a, size_t mark) { a->used = mark; }
static inline size_t afv_arena_free(const AfvArena *a) { return a->size - a->used; }

/* Growable byte buffer in an arena. It grows in place while it is the last
 * allocation and moves to a fresh block otherwise, so `data` may change on
 * every append. */
typedef struct {
    AfvArena *arena;
    uint8_t *data;
    size_t len;
    size_t cap;
    int oom;
} AfvBuf;

void afv_buf_init(AfvBuf *b, AfvArena *a);
int afv_buf_append(AfvBuf *b, const void *p, size_t n);
int afv_buf_putc(AfvBuf *b, char c);
int afv_buf_puts(AfvBuf *b, const char *s);
int afv_buf_printf(AfvBuf *b, const char *fmt, ...);
/* NUL-terminates and returns the data (still owned by the arena). */
char *afv_buf_cstr(AfvBuf *b);

#endif
