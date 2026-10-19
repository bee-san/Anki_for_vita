/* sqlite_vfs.c: SQLite's operating-system layer for a build with SQLITE_OS_OTHER=1 (the Vita has
 * no Unix VFS: no ioctl, no mmap, no fcntl locks), over the POSIX calls VitaSDK's newlib maps to
 * sceIo* (open, pread, pwrite, ftruncate, fsync, fstat, unlink, access, getentropy). It builds
 * on the host too, where engine/rslib runs the same sync tests through it.
 *
 * Its rules, which the bridge's use of SQLite keeps:
 * - One process, and one connection per database file at a time. There is no file locking at all
 *   (xLock/xUnlock succeed). rslib opens the collection with locking_mode=EXCLUSIVE, and the
 *   build sets SQLITE_DEFAULT_LOCKING_MODE=1 so the media database is exclusive too: SQLite then
 *   keeps WAL's index in heap memory and never needs shared memory (the io methods are version 1,
 *   no xShm*). The bridge's calls run one at a time on one thread, and each opens the media
 *   database once and closes it before the next.
 * - Temporary files (VACUUM's copy, sort spills) go to a directory the bridge names
 *   (afv_sqlite_vfs_set_temp_dir: the collection's), deleted on close, never to memory.
 * - No atomic-write or safe-append claims (xDeviceCharacteristics 0): SQLite does all its own
 *   journaling. xSync is fsync.
 *
 * Part of Anki for Vita; linked with rslib, so AGPL-3.0-or-later (engine/rslib). */
/* pread, pwrite, ftruncate, fsync, usleep, getentropy: POSIX and BSD calls, also under -std=c99 */
#define _DEFAULT_SOURCE 1
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include "sqlite3.h"

#ifdef __vita__
#include <psp2/kernel/rng.h>
#include <psp2/kernel/threadmgr.h>
#endif

#define AFV_MAX_PATH 512

typedef struct AfvFile {
    sqlite3_file base;
    int fd;
    char *delete_on_close; /* malloc'ed path, or NULL */
} AfvFile;

static char g_temp_dir[AFV_MAX_PATH] = "";
static unsigned g_temp_counter = 0;

/* The directory for SQLite's temporary files; NULL or "" restores the default (the current
 * directory). Called by the bridge before it opens a collection. */
int afv_sqlite_vfs_set_temp_dir(const char *dir)
{
    if (!dir) {
        g_temp_dir[0] = 0;
        return SQLITE_OK;
    }
    size_t n = strlen(dir);
    if (n + 40 >= sizeof g_temp_dir)
        return SQLITE_TOOBIG;
    memcpy(g_temp_dir, dir, n + 1);
    return SQLITE_OK;
}

static int afv_close(sqlite3_file *f)
{
    AfvFile *p = (AfvFile *)f;
    int rc = close(p->fd) == 0 ? SQLITE_OK : SQLITE_IOERR_CLOSE;
    p->fd = -1;
    if (p->delete_on_close) {
        unlink(p->delete_on_close);
        sqlite3_free(p->delete_on_close);
        p->delete_on_close = NULL;
    }
    return rc;
}

static int afv_read(sqlite3_file *f, void *buf, int amt, sqlite3_int64 off)
{
    AfvFile *p = (AfvFile *)f;
    unsigned char *out = buf;
    int got = 0;
    while (got < amt) {
        ssize_t n = pread(p->fd, out + got, (size_t)(amt - got), (off_t)(off + got));
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return SQLITE_IOERR_READ;
        }
        if (n == 0)
            break;
        got += (int)n;
    }
    if (got < amt) {
        memset(out + got, 0, (size_t)(amt - got)); /* SQLite requires the rest zeroed */
        return SQLITE_IOERR_SHORT_READ;
    }
    return SQLITE_OK;
}

static int afv_write(sqlite3_file *f, const void *buf, int amt, sqlite3_int64 off)
{
    AfvFile *p = (AfvFile *)f;
    const unsigned char *in = buf;
    int put = 0;
    while (put < amt) {
        ssize_t n = pwrite(p->fd, in + put, (size_t)(amt - put), (off_t)(off + put));
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return errno == ENOSPC ? SQLITE_FULL : SQLITE_IOERR_WRITE;
        }
        if (n == 0)
            return SQLITE_IOERR_WRITE;
        put += (int)n;
    }
    return SQLITE_OK;
}

static int afv_truncate(sqlite3_file *f, sqlite3_int64 size)
{
    AfvFile *p = (AfvFile *)f;
    return ftruncate(p->fd, (off_t)size) == 0 ? SQLITE_OK : SQLITE_IOERR_TRUNCATE;
}

static int afv_sync(sqlite3_file *f, int flags)
{
    (void)flags;
    AfvFile *p = (AfvFile *)f;
    return fsync(p->fd) == 0 ? SQLITE_OK : SQLITE_IOERR_FSYNC;
}

static int afv_file_size(sqlite3_file *f, sqlite3_int64 *size)
{
    AfvFile *p = (AfvFile *)f;
    struct stat st;
    if (fstat(p->fd, &st) != 0)
        return SQLITE_IOERR_FSTAT;
    *size = (sqlite3_int64)st.st_size;
    return SQLITE_OK;
}

/* No file locks: one process, one connection per file (see the top of this file). */
static int afv_lock(sqlite3_file *f, int level)
{
    (void)f;
    (void)level;
    return SQLITE_OK;
}

static int afv_unlock(sqlite3_file *f, int level)
{
    (void)f;
    (void)level;
    return SQLITE_OK;
}

static int afv_check_reserved(sqlite3_file *f, int *out)
{
    (void)f;
    *out = 0;
    return SQLITE_OK;
}

static int afv_file_control(sqlite3_file *f, int op, void *arg)
{
    (void)f;
    (void)op;
    (void)arg;
    return SQLITE_NOTFOUND;
}

static int afv_sector_size(sqlite3_file *f)
{
    (void)f;
    return 4096;
}

static int afv_device_characteristics(sqlite3_file *f)
{
    (void)f;
    return 0;
}

static const sqlite3_io_methods afv_io = {
    1, afv_close, afv_read, afv_write, afv_truncate, afv_sync, afv_file_size, afv_lock,
    afv_unlock, afv_check_reserved, afv_file_control, afv_sector_size, afv_device_characteristics,
    NULL, NULL, NULL, NULL, /* version 1: no xShmMap, xShmLock, xShmBarrier, xShmUnmap */
    NULL, NULL,             /* no xFetch, xUnfetch (no mmap) */
};

static int afv_randomness(sqlite3_vfs *vfs, int n, char *out);

static int afv_open(sqlite3_vfs *vfs, const char *name, sqlite3_file *file, int flags, int *out_flags)
{
    AfvFile *p = (AfvFile *)file;
    char temp[AFV_MAX_PATH + 64]; /* the directory (< AFV_MAX_PATH - 40) and a 34-byte name */
    memset(p, 0, sizeof *p);
    p->fd = -1;
    if (!name) {
        /* A temporary file: in the bridge's directory, deleted on close. */
        unsigned char r[8];
        afv_randomness(vfs, (int)sizeof r, (char *)r);
        int n = snprintf(temp, sizeof temp, "%s%setilqs_%02x%02x%02x%02x%02x%02x_%u", g_temp_dir,
                         g_temp_dir[0] && g_temp_dir[strlen(g_temp_dir) - 1] != '/' ? "/" : "", r[0], r[1],
                         r[2], r[3], r[4], r[5], ++g_temp_counter);
        if (n < 0 || n >= AFV_MAX_PATH)
            return SQLITE_CANTOPEN;
        name = temp;
        flags |= SQLITE_OPEN_DELETEONCLOSE;
    }
    int oflags = 0;
    if (flags & SQLITE_OPEN_READWRITE)
        oflags |= O_RDWR;
    else
        oflags |= O_RDONLY;
    if (flags & SQLITE_OPEN_CREATE)
        oflags |= O_CREAT;
    if (flags & SQLITE_OPEN_EXCLUSIVE)
        oflags |= O_EXCL;
#ifdef O_BINARY
    oflags |= O_BINARY;
#endif
    int fd = open(name, oflags, 0644);
    if (fd < 0 && (flags & SQLITE_OPEN_READWRITE) && errno != ENOENT && errno != EEXIST) {
        /* a read-only file: open it read-only and say so, as os_unix.c does */
        fd = open(name, O_RDONLY);
        if (fd >= 0)
            flags = (flags & ~(SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE)) | SQLITE_OPEN_READONLY;
    }
    if (fd < 0)
        return SQLITE_CANTOPEN;
    if (flags & SQLITE_OPEN_DELETEONCLOSE) {
        size_t n = strlen(name) + 1;
        p->delete_on_close = sqlite3_malloc((int)n);
        if (!p->delete_on_close) {
            close(fd);
            unlink(name);
            return SQLITE_NOMEM;
        }
        memcpy(p->delete_on_close, name, n);
    }
    p->fd = fd;
    p->base.pMethods = &afv_io;
    if (out_flags)
        *out_flags = flags;
    return SQLITE_OK;
}

static int afv_delete(sqlite3_vfs *vfs, const char *name, int sync_dir)
{
    (void)vfs;
    (void)sync_dir; /* newlib cannot open a directory to fsync it; the memory card has no such cache */
    if (unlink(name) != 0)
        return errno == ENOENT ? SQLITE_IOERR_DELETE_NOENT : SQLITE_IOERR_DELETE;
    return SQLITE_OK;
}

static int afv_access(sqlite3_vfs *vfs, const char *name, int flags, int *out)
{
    (void)vfs;
    struct stat st;
    if (stat(name, &st) != 0) {
        *out = 0;
        return SQLITE_OK;
    }
    if (flags == SQLITE_ACCESS_EXISTS)
        /* as os_unix.c: an empty regular file (a journal left empty) counts as absent */
        *out = !S_ISREG(st.st_mode) || st.st_size > 0;
    else if (flags == SQLITE_ACCESS_READWRITE)
        *out = access(name, W_OK) == 0;
    else
        *out = 1;
    return SQLITE_OK;
}

static int is_absolute(const char *path)
{
    if (path[0] == '/')
        return 1;
    /* "ux0:..." and other Vita device paths */
    const char *colon = strchr(path, ':');
    const char *slash = strchr(path, '/');
    return colon && (!slash || colon < slash);
}

static int afv_full_pathname(sqlite3_vfs *vfs, const char *name, int n, char *out)
{
    (void)vfs;
    if (is_absolute(name)) {
        if ((int)strlen(name) >= n)
            return SQLITE_CANTOPEN;
        strcpy(out, name);
        return SQLITE_OK;
    }
    char cwd[AFV_MAX_PATH];
    if (!getcwd(cwd, sizeof cwd))
        return SQLITE_IOERR;
    if ((int)(strlen(cwd) + 1 + strlen(name)) >= n)
        return SQLITE_CANTOPEN;
    snprintf(out, (size_t)n, "%s/%s", cwd, name);
    return SQLITE_OK;
}

static int afv_randomness(sqlite3_vfs *vfs, int n, char *out)
{
    (void)vfs;
    int done = 0;
#ifdef __vita__
    while (done < n) {
        int chunk = n - done > 64 ? 64 : n - done;
        if (sceKernelGetRandomNumber(out + done, (unsigned)chunk) < 0)
            break;
        done += chunk;
    }
#else
    while (done < n) {
        int chunk = n - done > 256 ? 256 : n - done;
        if (getentropy(out + done, (size_t)chunk) != 0)
            break;
        done += chunk;
    }
#endif
    if (done < n) { /* never expected; SQLite only needs unpredictable temp names and seeds */
        struct timeval tv;
        gettimeofday(&tv, NULL);
        unsigned x = (unsigned)tv.tv_usec ^ (unsigned)tv.tv_sec;
        for (; done < n; done++) {
            x = x * 1103515245u + 12345u;
            out[done] = (char)(x >> 16);
        }
    }
    return n;
}

static int afv_sleep(sqlite3_vfs *vfs, int micros)
{
    (void)vfs;
#ifdef __vita__
    sceKernelDelayThread((unsigned)micros);
#else
    usleep((useconds_t)micros);
#endif
    return micros;
}

static int afv_current_time_int64(sqlite3_vfs *vfs, sqlite3_int64 *out)
{
    (void)vfs;
    struct timeval tv;
    gettimeofday(&tv, NULL);
    /* Julian day number in milliseconds: the Unix epoch is day 2440587.5 */
    *out = (sqlite3_int64)210866760000000LL + (sqlite3_int64)tv.tv_sec * 1000 + tv.tv_usec / 1000;
    return SQLITE_OK;
}

static int afv_current_time(sqlite3_vfs *vfs, double *out)
{
    sqlite3_int64 ms;
    afv_current_time_int64(vfs, &ms);
    *out = (double)ms / 86400000.0;
    return SQLITE_OK;
}

static int afv_get_last_error(sqlite3_vfs *vfs, int n, char *out)
{
    (void)vfs;
    if (n > 0)
        snprintf(out, (size_t)n, "errno %d", errno);
    return errno;
}

static sqlite3_vfs afv_vfs = {
    2,                    /* iVersion: xCurrentTimeInt64 */
    sizeof(AfvFile),     /* szOsFile */
    AFV_MAX_PATH,        /* mxPathname */
    NULL,                 /* pNext */
    "afv",                /* zName */
    NULL,                 /* pAppData */
    afv_open,
    afv_delete,
    afv_access,
    afv_full_pathname,
    NULL, NULL, NULL, NULL, /* xDlOpen, xDlError, xDlSym, xDlClose: SQLITE_OMIT_LOAD_EXTENSION */
    afv_randomness,
    afv_sleep,
    afv_current_time,
    afv_get_last_error,
    afv_current_time_int64,
    NULL, NULL, NULL,     /* version 3: xSetSystemCall, xGetSystemCall, xNextSystemCall */
};

/* SQLITE_OS_OTHER: SQLite calls these from sqlite3_initialize / sqlite3_shutdown. */
int sqlite3_os_init(void)
{
    return sqlite3_vfs_register(&afv_vfs, 1);
}

int sqlite3_os_end(void)
{
    return SQLITE_OK;
}

/* ---- mutexes ----
 * With SQLITE_OS_OTHER SQLite compiles only its no-op mutexes (mutex.h picks SQLITE_MUTEX_NOOP for
 * any OS but Unix and Windows), and rusqlite refuses a SQLite whose mutexes are no-ops
 * (inner_connection.rs: the "magic value 8"). These are mutex_unix.c's, on the pthreads of the
 * Vita's newlib (pthread-embedded) or the host's, installed by afv_sqlite_preinit() through
 * sqlite3_config(SQLITE_CONFIG_MUTEX) before SQLite starts. */
#include <pthread.h>

struct sqlite3_mutex {
    pthread_mutex_t m;
    int id;
};

#define AFV_STATIC_MUTEXES 12 /* SQLITE_MUTEX_STATIC_MAIN (2) .. SQLITE_MUTEX_STATIC_VFS3 (13) */
static struct sqlite3_mutex g_static[AFV_STATIC_MUTEXES];

static int afv_mutex_init(void)
{
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    for (int i = 0; i < AFV_STATIC_MUTEXES; i++) {
        pthread_mutex_init(&g_static[i].m, &a);
        g_static[i].id = i + 2;
    }
    pthread_mutexattr_destroy(&a);
    return SQLITE_OK;
}

static int afv_mutex_end(void)
{
    for (int i = 0; i < AFV_STATIC_MUTEXES; i++)
        pthread_mutex_destroy(&g_static[i].m);
    return SQLITE_OK;
}

static sqlite3_mutex *afv_mutex_alloc(int id)
{
    if (id == SQLITE_MUTEX_FAST || id == SQLITE_MUTEX_RECURSIVE) {
        /* malloc, not sqlite3_malloc: SQLite allocates its first mutex inside sqlite3_initialize,
         * and sqlite3_malloc would start sqlite3_initialize again (mutex_unix.c uses SQLite's
         * internal allocator, which does not) */
        sqlite3_mutex *p = malloc(sizeof *p);
        if (!p)
            return NULL;
        pthread_mutexattr_t a;
        pthread_mutexattr_init(&a);
        if (id == SQLITE_MUTEX_RECURSIVE)
            pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
        pthread_mutex_init(&p->m, &a);
        pthread_mutexattr_destroy(&a);
        p->id = id;
        return p;
    }
    if (id < 2 || id >= 2 + AFV_STATIC_MUTEXES)
        return NULL;
    return &g_static[id - 2];
}

static void afv_mutex_free(sqlite3_mutex *p)
{
    if (p && (p->id == SQLITE_MUTEX_FAST || p->id == SQLITE_MUTEX_RECURSIVE)) {
        pthread_mutex_destroy(&p->m);
        free(p);
    }
}

static void afv_mutex_enter(sqlite3_mutex *p)
{
    pthread_mutex_lock(&p->m);
}

static int afv_mutex_try(sqlite3_mutex *p)
{
    return pthread_mutex_trylock(&p->m) == 0 ? SQLITE_OK : SQLITE_BUSY;
}

static void afv_mutex_leave(sqlite3_mutex *p)
{
    pthread_mutex_unlock(&p->m);
}

static const sqlite3_mutex_methods afv_mutex_methods = {
    afv_mutex_init, afv_mutex_end, afv_mutex_alloc, afv_mutex_free,
    afv_mutex_enter, afv_mutex_try, afv_mutex_leave, NULL, NULL, /* xMutexHeld/Notheld: debug only */
};

/* Called once by the bridge before any SQLite use: real mutexes, then SQLite's start (which
 * registers the VFS through sqlite3_os_init). */
int afv_sqlite_preinit(void)
{
    int rc = sqlite3_config(SQLITE_CONFIG_MUTEX, &afv_mutex_methods);
    if (rc != SQLITE_OK)
        return rc;
    return sqlite3_initialize();
}
