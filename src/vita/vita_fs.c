/* Anki for Vita's files on the console (src/vita/vita_fs.h): AfvFs over sceIo. */
#include "vita_fs.h"

#include <psp2/io/dirent.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/threadmgr.h>
#include <pthread.h>
#include <string.h>

#include "errors.h"

#define SCE_ENOENT 0x80010002u /* SCE_ERROR_ERRNO_ENOENT */
#define SCE_EEXIST 0x80010011u /* SCE_ERROR_ERRNO_EEXIST */
#define IO_CHUNK (1u << 20)    /* one sceIoRead/sceIoWrite at most (SceSize; the int results) */

typedef struct {
    SceUID fd;
    int used;
} VitaFile;

static VitaFile files[AFV_VITA_FS_FILES];
static pthread_mutex_t files_mu = PTHREAD_MUTEX_INITIALIZER; /* (the table, for a reader on another thread: F1) */

static int v_open(void *ud, const char *path, int mode, void **fh)
{
    SceUID fd;
    (void)ud;
    pthread_mutex_lock(&files_mu);
    for (size_t i = 0; i < AFV_VITA_FS_FILES; i++) {
        if (files[i].used)
            continue;
        files[i].used = 1; /* (claimed before the open, under the lock) */
        pthread_mutex_unlock(&files_mu);
        fd = mode == 'w' ? sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666)
                         : sceIoOpen(path, SCE_O_RDONLY, 0);
        if (fd < 0) {
            pthread_mutex_lock(&files_mu);
            files[i].used = 0;
            pthread_mutex_unlock(&files_mu);
            return AFV_E_SYNC_LOCAL;
        }
        files[i].fd = fd;
        *fh = &files[i];
        return 0;
    }
    pthread_mutex_unlock(&files_mu);
    return AFV_E_SYNC_LOCAL; /* the table is full */
}

static int v_read(void *ud, void *fh, void *buf, size_t n)
{
    VitaFile *f = (VitaFile *)fh;
    SceSSize k;
    (void)ud;
    if (n > IO_CHUNK)
        n = IO_CHUNK; /* a short read is allowed: the caller loops */
    k = sceIoRead(f->fd, buf, (SceSize)n);
    return k < 0 ? AFV_E_SYNC_LOCAL : (int)k;
}

static int v_write(void *ud, void *fh, const void *buf, size_t n)
{
    VitaFile *f = (VitaFile *)fh;
    const char *p = (const char *)buf;
    (void)ud;
    while (n) {
        SceSSize k = sceIoWrite(f->fd, p, (SceSize)(n > IO_CHUNK ? IO_CHUNK : n));
        if (k <= 0)
            return AFV_E_SYNC_LOCAL; /* (the card full: SCE_ERROR_ERRNO_ENOSPC) */
        p += k;
        n -= (size_t)k;
    }
    return 0;
}

static int v_close(void *ud, void *fh, int flush)
{
    VitaFile *f = (VitaFile *)fh;
    int rc = 0;
    (void)ud;
    if (!f || !f->used)
        return AFV_E_SYNC_LOCAL;
    if (flush && sceIoSyncByFd(f->fd, 0) < 0)
        rc = AFV_E_SYNC_LOCAL;
    if (sceIoClose(f->fd) < 0)
        rc = AFV_E_SYNC_LOCAL;
    pthread_mutex_lock(&files_mu);
    f->used = 0;
    f->fd = -1;
    pthread_mutex_unlock(&files_mu);
    return rc;
}

static int v_size(void *ud, const char *path, uint64_t *out)
{
    SceIoStat st;
    (void)ud;
    memset(&st, 0, sizeof(st));
    if (sceIoGetstat(path, &st) < 0 || !SCE_S_ISREG(st.st_mode) || st.st_size < 0)
        return AFV_E_SYNC_LOCAL;
    *out = (uint64_t)st.st_size;
    return 0;
}

static int v_rename(void *ud, const char *from, const char *to)
{
    SceIoStat st;
    (void)ud;
    if (sceIoGetstat(to, &st) >= 0) /* sceIoRename does not replace: the target must not exist */
        return AFV_E_SYNC_LOCAL;
    return sceIoRename(from, to) < 0 ? AFV_E_SYNC_LOCAL : 0;
}

static int v_remove(void *ud, const char *path)
{
    int rc = sceIoRemove(path);
    (void)ud;
    return rc < 0 && (unsigned)rc != SCE_ENOENT ? AFV_E_SYNC_LOCAL : 0;
}

/* The directory's entries to the storage: sceIoSync on its device ("ux0:" of "ux0:data/..."). */
static int v_sync(void *ud, const char *dir)
{
    char dev[16];
    const char *colon = strchr(dir, ':');
    size_t n = colon ? (size_t)(colon - dir) + 1 : 0;
    (void)ud;
    if (!n || n >= sizeof(dev)) {
        memcpy(dev, "ux0:", 5); /* a relative path: the app's files are on ux0: */
    } else {
        memcpy(dev, dir, n);
        dev[n] = '\0';
    }
    return sceIoSync(dev, 0) < 0 ? AFV_E_SYNC_LOCAL : 0;
}

static int v_list(void *ud, const char *dir, int (*fn)(void *ctx, const char *name, int is_dir), void *ctx)
{
    SceIoDirent e; /* 352 bytes on the stack: the engine lists a directory inside another's listing */
    SceUID d = sceIoDopen(dir);
    int rc = 0, k;
    (void)ud;
    if (d < 0)
        return (unsigned)d == SCE_ENOENT ? 0 : AFV_E_SYNC_LOCAL;
    for (;;) {
        memset(&e, 0, sizeof(e));
        if ((k = sceIoDread(d, &e)) <= 0) {
            if (k < 0)
                rc = AFV_E_SYNC_LOCAL;
            break;
        }
        e.d_name[sizeof(e.d_name) - 1] = '\0';
        if (!strcmp(e.d_name, ".") || !strcmp(e.d_name, ".."))
            continue;
        if ((rc = fn(ctx, e.d_name, SCE_S_ISDIR(e.d_stat.st_mode))) < 0)
            break;
        rc = 0;
    }
    sceIoDclose(d);
    return rc < 0 ? rc : 0;
}

static int v_seek(void *ud, void *fh, uint64_t off)
{
    VitaFile *f = (VitaFile *)fh;
    (void)ud;
    return sceIoLseek(f->fd, (SceOff)off, SCE_SEEK_SET) == (SceOff)off ? 0 : AFV_E_SYNC_LOCAL;
}

static void v_sleep_ms(void *ud, unsigned ms)
{
    (void)ud;
    sceKernelDelayThread((SceUInt)ms * 1000u);
}

static int v_rmdir(void *ud, const char *dir)
{
    int rc = sceIoRmdir(dir);
    (void)ud;
    return rc < 0 && (unsigned)rc != SCE_ENOENT ? AFV_E_SYNC_LOCAL : 0;
}

static int v_mkdir(void *ud, const char *dir)
{
    int rc = sceIoMkdir(dir, 0777);
    (void)ud;
    return rc < 0 && (unsigned)rc != SCE_EEXIST ? AFV_E_SYNC_LOCAL : 0;
}

void afv_vita_fs(AfvFs *fs)
{
    memset(fs, 0, sizeof(*fs));
    fs->open = v_open;
    fs->read = v_read;
    fs->write = v_write;
    fs->close = v_close;
    fs->size = v_size;
    fs->rename = v_rename;
    fs->remove = v_remove;
    fs->sync = v_sync;
    fs->list = v_list;
    fs->mkdir = v_mkdir;
    fs->seek = v_seek;
    fs->sleep_ms = v_sleep_ms;
    fs->rmdir = v_rmdir;
}
