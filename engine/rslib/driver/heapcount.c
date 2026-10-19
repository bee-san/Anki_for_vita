/* heapcount.so: counts every heap byte a host process has in use (LD_PRELOAD), for
 * engine/rslib's RAM table: Rust's allocations, SQLite's, zstd's and rustls/ring's all go
 * through malloc. Bytes are malloc_usable_size's (what the allocator handed out), so a figure is
 * at most a few percent above the bytes asked for. rsl_driver reads it through dlsym:
 *   void heapcount_stats(uint64_t *current, uint64_t *peak);  void heapcount_reset_peak(void);
 * Build: cc -O2 -shared -fPIC -o heapcount.so heapcount.c */
#define _GNU_SOURCE
#include <malloc.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

extern void *__libc_malloc(size_t);
extern void *__libc_calloc(size_t, size_t);
extern void *__libc_realloc(void *, size_t);
extern void *__libc_memalign(size_t, size_t);
extern void __libc_free(void *);

static _Atomic uint64_t g_cur, g_peak;

static void add(void *p)
{
    if (!p)
        return;
    uint64_t n = malloc_usable_size(p);
    uint64_t c = atomic_fetch_add_explicit(&g_cur, n, memory_order_relaxed) + n;
    uint64_t pk = atomic_load_explicit(&g_peak, memory_order_relaxed);
    while (c > pk && !atomic_compare_exchange_weak_explicit(&g_peak, &pk, c, memory_order_relaxed,
                                                            memory_order_relaxed))
        ;
}

static void sub(void *p)
{
    if (p)
        atomic_fetch_sub_explicit(&g_cur, malloc_usable_size(p), memory_order_relaxed);
}

void heapcount_stats(uint64_t *current, uint64_t *peak)
{
    if (current)
        *current = atomic_load(&g_cur);
    if (peak)
        *peak = atomic_load(&g_peak);
}

void heapcount_reset_peak(void)
{
    atomic_store(&g_peak, atomic_load(&g_cur));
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
        atomic_fetch_sub_explicit(&g_cur, before, memory_order_relaxed);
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
