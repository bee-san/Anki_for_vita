/* A wipe the compiler cannot drop: the sync's secrets (the password the Account page reads from
 * the keyboard, the account file's host key) are cleared as soon as they are no longer needed, also
 * from buffers that are never read again, where a plain memset may be removed as a dead store. The
 * empty asm takes the buffer's address and clobbers memory, so the compiler must assume the bytes are
 * read after the memset. */
#ifndef AFV_SECURE_WIPE_H
#define AFV_SECURE_WIPE_H
#include <stddef.h>
#include <string.h>

static inline void afv_secure_wipe(void *p, size_t n)
{
    if (!p || !n)
        return;
    memset(p, 0, n);
    __asm__ __volatile__("" : : "r"(p) : "memory");
}

#endif
