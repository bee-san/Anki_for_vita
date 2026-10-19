/* SQLite's VFS on the console (vita/CMakeLists.txt builds SQLite with SQLITE_OS_OTHER=1: no Unix
 * VFS; this file's sqlite3_os_init registers "afv-sceio" as the default). Files over sceIo.
 *
 * What it does not do, and why that is safe here:
 * - No temporary files. SQLITE_TEMP_STORE=3 keeps temporary tables, statement journals and the
 *   sorter in memory (cmake/Deps.cmake), and the engine never ATTACHes (so no super-journal): an
 *   open without a name is refused with SQLITE_CANTOPEN rather than given a file.
 * - No locks: xLock, xUnlock and xCheckReservedLock do nothing. The app is one process with one
 *   connection per file (the collection's and the media database's, on the engine's single sync
 *   thread, SQLITE_THREADSAFE=0), and the files are in its private directory
 *   (ux0:data/Anki_for_vita/private), which no other app writes: there is nobody to exclude.
 *   Other apps reach the app only through the inbox/outbox files (docs/interface.md), never the
 *   databases.
 * - No WAL and no mmap (SQLITE_OMIT_WAL, SQLITE_MAX_MMAP_SIZE=0): version 1 methods suffice.
 * - xTruncate is sceIoChstatByFd with SCE_CST_SIZE: the call newlib's ftruncate makes in the
 *   VitaSDK (libc.a lib_a-truncate.o imports sceIoChstatByFd). Its behaviour on the console's
 *   exFAT is unmeasured. The engine's journals are PERSIST (src/core/col.c, media.c), which
 *   zeroes the journal's header instead of truncating it on every commit; SQLite still truncates
 *   when a journal grows past journal_size_limit and when a rollback shrinks the database, so a
 *   failing truncate is an error, never ignored.
 * - No malloc: the file object is the VitaFile SQLite allocates (szOsFile). */
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/rng.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/rtc.h>
#include <string.h>

#include "sqlite3.h"

#if !defined(SQLITE_OS_OTHER) || SQLITE_OS_OTHER != 1
#error "src/vita/sqlite_vfs.c is the VFS of an SQLITE_OS_OTHER=1 build (vita/CMakeLists.txt)"
#endif

#define VFS_NAME "afv-sceio"
#define PATH_MAX_ 1024
#define SCE_ENOENT 0x80010002u        /* SCE_ERROR_ERRNO_ENOENT */
#define SCE_ENOSPC 0x8001001Cu        /* SCE_ERROR_ERRNO_ENOSPC */
#define RTC_JULIAN_MS 148731163200000LL /* 0001-01-01 00:00 UTC as Julian day milliseconds */
#define IO_CHUNK (1 << 20)

typedef struct {
    sqlite3_file base; /* first: SQLite's pointer is to this */
    SceUID fd;
    int flags;
    const char *name;  /* SQLite keeps it valid until xClose */
} VitaFile;

static int last_error; /* the last SCE error code, for xGetLastError */

static int fail(int sce, int sqlite_rc)
{
    last_error = sce;
    return sqlite_rc;
}

static int device_sync(const char *path)
{
    char dev[16];
    const char *colon = strchr(path, ':');
    size_t n = colon ? (size_t)(colon - path) + 1 : 0;
    if (!n || n >= sizeof(dev))
        return 0;
    memcpy(dev, path, n);
    dev[n] = '\0';
    return sceIoSync(dev, 0);
}

/* ---------------- the file ---------------- */

static int f_close(sqlite3_file *pf)
{
    VitaFile *f = (VitaFile *)pf;
    int rc = sceIoClose(f->fd);
    if ((f->flags & SQLITE_OPEN_DELETEONCLOSE) && f->name)
        sceIoRemove(f->name);
    f->fd = -1;
    return rc < 0 ? fail(rc, SQLITE_IOERR_CLOSE) : SQLITE_OK;
}

static int f_read(sqlite3_file *pf, void *buf, int amt, sqlite3_int64 off)
{
    VitaFile *f = (VitaFile *)pf;
    char *p = (char *)buf;
    int got = 0;
    while (got < amt) {
        int k = sceIoPread(f->fd, p + got, (SceSize)(amt - got), (SceOff)(off + got));
        if (k < 0)
            return fail(k, SQLITE_IOERR_READ);
        if (k == 0)
            break;
        got += k;
    }
    if (got < amt) {
        memset(p + got, 0, (size_t)(amt - got)); /* SQLite requires the rest zeroed */
        return SQLITE_IOERR_SHORT_READ;
    }
    return SQLITE_OK;
}

static int f_write(sqlite3_file *pf, const void *buf, int amt, sqlite3_int64 off)
{
    VitaFile *f = (VitaFile *)pf;
    const char *p = (const char *)buf;
    int done = 0;
    while (done < amt) {
        int n = amt - done > IO_CHUNK ? IO_CHUNK : amt - done;
        int k = sceIoPwrite(f->fd, p + done, (SceSize)n, (SceOff)(off + done));
        if (k <= 0)
            return fail(k, (unsigned)k == SCE_ENOSPC ? SQLITE_FULL : SQLITE_IOERR_WRITE);
        done += k;
    }
    return SQLITE_OK;
}

static int f_truncate(sqlite3_file *pf, sqlite3_int64 size)
{
    VitaFile *f = (VitaFile *)pf;
    SceIoStat st;
    int rc;
    memset(&st, 0, sizeof(st));
    st.st_size = (SceOff)size;
    rc = sceIoChstatByFd(f->fd, &st, SCE_CST_SIZE);
    return rc < 0 ? fail(rc, SQLITE_IOERR_TRUNCATE) : SQLITE_OK;
}

static int f_sync(sqlite3_file *pf, int flags)
{
    VitaFile *f = (VitaFile *)pf;
    int rc = sceIoSyncByFd(f->fd, 0);
    (void)flags;
    return rc < 0 ? fail(rc, SQLITE_IOERR_FSYNC) : SQLITE_OK;
}

static int f_size(sqlite3_file *pf, sqlite3_int64 *out)
{
    VitaFile *f = (VitaFile *)pf;
    SceIoStat st;
    int rc;
    memset(&st, 0, sizeof(st));
    if ((rc = sceIoGetstatByFd(f->fd, &st)) < 0)
        return fail(rc, SQLITE_IOERR_FSTAT);
    *out = (sqlite3_int64)st.st_size;
    return SQLITE_OK;
}

/* One process, one connection per file (the header comment): no lock is ever contended. */
static int f_lock(sqlite3_file *pf, int level)
{
    (void)pf;
    (void)level;
    return SQLITE_OK;
}

static int f_unlock(sqlite3_file *pf, int level)
{
    (void)pf;
    (void)level;
    return SQLITE_OK;
}

static int f_check_reserved(sqlite3_file *pf, int *out)
{
    (void)pf;
    *out = 0;
    return SQLITE_OK;
}

static int f_control(sqlite3_file *pf, int op, void *arg)
{
    (void)pf;
    (void)op;
    (void)arg;
    return SQLITE_NOTFOUND;
}

static int f_sector(sqlite3_file *pf)
{
    (void)pf;
    return 512;
}

static int f_device(sqlite3_file *pf)
{
    (void)pf;
    return 0; /* nothing assumed: SQLite takes the safe paths */
}

static const sqlite3_io_methods methods = {
    .iVersion = 1, /* no xShm* (no WAL), no xFetch (no mmap) */
    .xClose = f_close,
    .xRead = f_read,
    .xWrite = f_write,
    .xTruncate = f_truncate,
    .xSync = f_sync,
    .xFileSize = f_size,
    .xLock = f_lock,
    .xUnlock = f_unlock,
    .xCheckReservedLock = f_check_reserved,
    .xFileControl = f_control,
    .xSectorSize = f_sector,
    .xDeviceCharacteristics = f_device,
};

/* ---------------- the VFS ---------------- */

static int v_open(sqlite3_vfs *vfs, const char *name, sqlite3_file *pf, int flags, int *out_flags)
{
    VitaFile *f = (VitaFile *)pf;
    int mode = 0;
    SceUID fd;
    (void)vfs;
    f->base.pMethods = NULL; /* (a failed open must leave it NULL) */
    if (!name)
        return SQLITE_CANTOPEN; /* a temporary file: none with SQLITE_TEMP_STORE=3 */
    mode = flags & SQLITE_OPEN_READWRITE ? SCE_O_RDWR : SCE_O_RDONLY;
    if (flags & SQLITE_OPEN_CREATE)
        mode |= SCE_O_CREAT;
    if (flags & SQLITE_OPEN_EXCLUSIVE)
        mode |= SCE_O_EXCL;
    if ((fd = sceIoOpen(name, mode, 0666)) < 0)
        return fail(fd, SQLITE_CANTOPEN);
    f->fd = fd;
    f->flags = flags;
    f->name = name;
    f->base.pMethods = &methods;
    if (out_flags)
        *out_flags = flags;
    return SQLITE_OK;
}

static int v_delete(sqlite3_vfs *vfs, const char *name, int sync_dir)
{
    int rc = sceIoRemove(name);
    (void)vfs;
    if (rc < 0)
        return (unsigned)rc == SCE_ENOENT ? SQLITE_IOERR_DELETE_NOENT : fail(rc, SQLITE_IOERR_DELETE);
    if (sync_dir && (rc = device_sync(name)) < 0)
        return fail(rc, SQLITE_IOERR_DIR_FSYNC);
    return SQLITE_OK;
}

static int v_access(sqlite3_vfs *vfs, const char *name, int what, int *out)
{
    SceIoStat st;
    (void)vfs;
    memset(&st, 0, sizeof(st));
    if (sceIoGetstat(name, &st) < 0) {
        *out = 0;
        return SQLITE_OK;
    }
    /* As the Unix VFS: an empty regular file does not "exist" (an emptied journal is no journal). */
    if (what == SQLITE_ACCESS_EXISTS)
        *out = !SCE_S_ISREG(st.st_mode) || st.st_size > 0;
    else
        *out = 1; /* no permissions on the memory card's files */
    return SQLITE_OK;
}

static int v_full_pathname(sqlite3_vfs *vfs, const char *name, int n, char *out)
{
    size_t len = strlen(name);
    (void)vfs;
    if (len + 1 > (size_t)n)
        return SQLITE_CANTOPEN;
    memcpy(out, name, len + 1); /* the engine's paths are absolute already ("ux0:data/...") */
    return SQLITE_OK;
}

static int v_randomness(sqlite3_vfs *vfs, int n, char *out)
{
    int done = 0;
    (void)vfs;
    while (done < n) { /* at most 64 bytes per call */
        int k = n - done > 64 ? 64 : n - done;
        if (sceKernelGetRandomNumber(out + done, (SceSize)k) < 0)
            break;
        done += k;
    }
    return done;
}

static int v_sleep(sqlite3_vfs *vfs, int us)
{
    (void)vfs;
    sceKernelDelayThread(us > 0 ? (SceUInt)us : 0);
    return us;
}

static int v_time64(sqlite3_vfs *vfs, sqlite3_int64 *out)
{
    SceRtcTick t;
    (void)vfs;
    if (sceRtcGetCurrentTick(&t) < 0)
        return SQLITE_ERROR;
    *out = (sqlite3_int64)(t.tick / 1000u) + RTC_JULIAN_MS; /* ticks: microseconds since 0001-01-01 UTC */
    return SQLITE_OK;
}

static int v_time(sqlite3_vfs *vfs, double *out)
{
    sqlite3_int64 ms;
    int rc = v_time64(vfs, &ms);
    if (rc == SQLITE_OK)
        *out = (double)ms / 86400000.0;
    return rc;
}

static int v_last_error(sqlite3_vfs *vfs, int n, char *out)
{
    static const char hex[] = "0123456789ABCDEF";
    unsigned e = (unsigned)last_error;
    char s[16] = "sce 0x";
    (void)vfs;
    for (int i = 0; i < 8; i++)
        s[6 + i] = hex[(e >> (28 - 4 * i)) & 15u];
    s[14] = '\0';
    if (n > 0) {
        size_t k = (size_t)n - 1 < 14 ? (size_t)n - 1 : 14;
        memcpy(out, s, k);
        out[k] = '\0';
    }
    return last_error;
}

static sqlite3_vfs vfs = {
    .iVersion = 2, /* xCurrentTimeInt64 */
    .szOsFile = sizeof(VitaFile),
    .mxPathname = PATH_MAX_,
    .zName = VFS_NAME,
    .xOpen = v_open,
    .xDelete = v_delete,
    .xAccess = v_access,
    .xFullPathname = v_full_pathname,
    /* no xDl*: SQLITE_OMIT_LOAD_EXTENSION */
    .xRandomness = v_randomness,
    .xSleep = v_sleep,
    .xCurrentTime = v_time,
    .xGetLastError = v_last_error,
    .xCurrentTimeInt64 = v_time64,
};

int sqlite3_os_init(void)
{
    return sqlite3_vfs_register(&vfs, 1);
}

int sqlite3_os_end(void)
{
    return SQLITE_OK;
}
