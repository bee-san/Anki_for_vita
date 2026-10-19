/* heapcount.so: counts every heap byte a host process has in use (LD_PRELOAD), for
 * engine/rslib's RAM table: Rust's allocations, SQLite's, zstd's and rustls/ring's all go
 * through malloc. Bytes are malloc_usable_size's (what the allocator handed out), so a figure is
 * at most a few percent above the bytes asked for. rsl_driver reads it through dlsym:
 *   void heapcount_stats(uint64_t *current, uint64_t *peak);  void heapcount_reset_peak(void);
 * Build: cc -O2 -shared -fPIC -o heapcount.so heapcount.c */
#define _GNU_SOURCE
#include <malloc.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

extern void *__libc_malloc(size_t);
extern void *__libc_calloc(size_t, size_t);
extern void *__libc_realloc(void *, size_t);
extern void *__libc_memalign(size_t, size_t);
extern void __libc_free(void *);

/* GCC's atomic builtins (C99: no <stdatomic.h>) */
static uint64_t g_cur, g_peak;

static void add(void *p)
{
    if (!p)
        return;
    uint64_t n = malloc_usable_size(p);
    uint64_t c = __atomic_add_fetch(&g_cur, n, __ATOMIC_RELAXED);
    uint64_t pk = __atomic_load_n(&g_peak, __ATOMIC_RELAXED);
    while (c > pk && !__atomic_compare_exchange_n(&g_peak, &pk, c, 1, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
        ;
}

static void sub(void *p)
{
    if (p)
        __atomic_sub_fetch(&g_cur, (uint64_t)malloc_usable_size(p), __ATOMIC_RELAXED);
}

void heapcount_stats(uint64_t *current, uint64_t *peak)
{
    if (current)
        *current = __atomic_load_n(&g_cur, __ATOMIC_RELAXED);
    if (peak)
        *peak = __atomic_load_n(&g_peak, __ATOMIC_RELAXED);
}

void heapcount_reset_peak(void)
{
    __atomic_store_n(&g_peak, __atomic_load_n(&g_cur, __ATOMIC_RELAXED), __ATOMIC_RELAXED);
}

void *malloc(size_t n)
{
    void *p = __libc_malloc(n);
    add(p);
    return p;
}

void *calloc(size_t a, size_t b)
{
    void *p = __libc_calloc(a, b);
    add(p);
    return p;
}

void *realloc(void *old, size_t n)
{
    if (!old)
        return malloc(n);
    uint64_t before = malloc_usable_size(old);
    void *p = __libc_realloc(old, n);
    if (p || n == 0) {
        __atomic_sub_fetch(&g_cur, before, __ATOMIC_RELAXED);
        add(p);
    }
    return p;
}

void free(void *p)
{
    sub(p);
    __libc_free(p);
}

void *memalign(size_t align, size_t n)
{
    void *p = __libc_memalign(align, n);
    add(p);
    return p;
}

void *aligned_alloc(size_t align, size_t n)
{
    return memalign(align, n);
}

int posix_memalign(void **out, size_t align, size_t n)
{
    void *p = __libc_memalign(align, n);
    if (!p)
        return 12; /* ENOMEM */
    add(p);
    *out = p;
    return 0;
}

void *valloc(size_t n)
{
    return memalign(4096, n);
}
