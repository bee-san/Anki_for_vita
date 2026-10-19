/* The engine's files (docs/engine.md): the platform's (host/fs_posix.c over POSIX, src/vita/fs.c
 * over sceIo), and the interface's ways of writing and reading them (docs/interface.md, "Writing a
 * file"): a new file through <name>.tmp, a replaced one through <name>.old, because the Vita's
 * sceIoRename refuses an existing destination; a reader that finds only <name>.old reads it. */
#ifndef AFV_FS_H
#define AFV_FS_H

#include <stddef.h>
#include <stdint.h>

#include "arena.h"

typedef struct {
    void *ud;
    /* mode 'r': read; 'w': create or truncate. 0, or < 0. */
    int (*open)(void *ud, const char *path, int mode, void **fh);
    int (*read)(void *ud, void *fh, void *buf, size_t n);        /* > 0, 0 at the end, < 0 */
    int (*write)(void *ud, void *fh, const void *buf, size_t n); /* all n bytes: 0, or < 0 */
    int (*close)(void *ud, void *fh, int flush);                 /* flush: to the storage first */
    int (*size)(void *ud, const char *path, uint64_t *out);      /* a regular file: 0, else < 0 */
    int (*rename)(void *ud, const char *from, const char *to);   /* refuses an existing `to` */
    int (*remove)(void *ud, const char *path);                   /* an absent file is 0 */
    int (*sync)(void *ud, const char *path);                     /* the storage holding path */
    /* Each entry of dir to fn (its name, 1 for a directory); fn < 0 stops with it. A directory
     * that is not there has no entries. */
    int (*list)(void *ud, const char *dir, int (*fn)(void *ctx, const char *name, int is_dir), void *ctx);
    int (*mkdir)(void *ud, const char *dir);                     /* an existing one is 0 */
    int (*seek)(void *ud, void *fh, uint64_t off);               /* the next read or write at off */
    void (*sleep_ms)(void *ud, unsigned ms);                     /* a reader's wait (may be NULL) */
    int (*rmdir)(void *ud, const char *dir);                     /* an empty folder; absent is 0 */
} AfvFs;

#define AFV_PATH_MAX 512

/* A file of at most max bytes into a (NUL-terminated): 0, AFV_FS_ABSENT, AFV_E_TOO_LARGE, or < 0.
 * With old_too, a file that is not there but whose <path>.old is reads that (a replace stopped
 * between its renames). */
#define AFV_FS_ABSENT 1
int afv_fs_read(const AfvFs *fs, AfvArena *a, const char *path, size_t max, int old_too, char **data,
                size_t *len);
/* A file another program replaces by the .old rule (an index request): afv_fs_read with old_too, and
 * when neither <path> nor <path>.old is there, up to 3 more tries 100 ms apart (docs/interface.md:
 * a reader can fall between a writer's steps 2 and 4). */
int afv_fs_read_shared(const AfvFs *fs, AfvArena *a, const char *path, size_t max, char **data, size_t *len);
/* A new file: <path>.tmp written, flushed, closed, renamed to path, the storage synced. */
int afv_fs_write_new(const AfvFs *fs, const char *path, const void *data, size_t len);
/* A file that replaces one (docs/interface.md): <path>.tmp written; a leftover <path>.old
 * removed; path renamed to <path>.old; <path>.tmp to path; synced; <path>.old removed. A
 * leftover of an earlier stop (only <path>.old there) is put back first. */
int afv_fs_replace(const AfvFs *fs, const char *path, const void *data, size_t len);
/* Removes path and its .tmp and .old copies (sign out). */
int afv_fs_remove_all(const AfvFs *fs, const char *path);
/* The directory part of path (no trailing slash). */
void afv_fs_dir_of(const char *path, char *out, size_t cap);

#endif
