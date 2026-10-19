/* The Anki sync engine's files on the host (src/core/sync.h AfvFs over POSIX), for the host
 * tool and the tests. The Rubi app's are sceIo's (settings/anki_sync.c). */
#include "fs_posix.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "errors.h"

typedef struct {
    int fd;
} PosixFile;

static PosixFile files[8];
/* Tests only (audit F8): AFV_KILL_AT=N kills the process (SIGKILL) at its N-th file-system step that
 * changes something (a write, a flush, a rename, a removal, a sync), so a test can stop a sync at every
 * step whatever the host's speed. Unset: never. */
static long kill_at, kill_steps;
static void step(void)
{
    if (kill_at && ++kill_steps == kill_at)
        raise(SIGKILL);
}
static pthread_mutex_t files_mu = PTHREAD_MUTEX_INITIALIZER; /* (the table, for a reader on another thread: F1) */

static int p_open(void *ud, const char *path, int mode, void **fh)
{
    int fd;
    (void)ud;
    /* the app's private files are its own (0600), and a link put in their place is never followed */
    fd = mode == 'w' ? open(path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600) : open(path, O_RDONLY | O_NOFOLLOW);
    if (fd < 0)
        return AFV_E_SYNC_LOCAL;
    pthread_mutex_lock(&files_mu);
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++)
        if (!files[i].fd) {
            files[i].fd = fd + 1; /* (0: free) */
            *fh = &files[i];
            pthread_mutex_unlock(&files_mu);
            return 0;
        }
    pthread_mutex_unlock(&files_mu);
    close(fd);
    return AFV_E_SYNC_LOCAL;
}

static int p_read(void *ud, void *fh, void *buf, size_t n)
{
    PosixFile *f = (PosixFile *)fh;
    ssize_t k;
    (void)ud;
    do
        k = read(f->fd - 1, buf, n);
    while (k < 0 && errno == EINTR);
    return k < 0 ? AFV_E_SYNC_LOCAL : (int)k;
}

static int p_write(void *ud, void *fh, const void *buf, size_t n)
{
    step();
    PosixFile *f = (PosixFile *)fh;
    const char *p = (const char *)buf;
    (void)ud;
    while (n) {
        ssize_t k = write(f->fd - 1, p, n);
        if (k < 0 && errno == EINTR)
            continue;
        if (k <= 0)
            return AFV_E_SYNC_LOCAL;
        p += k;
        n -= (size_t)k;
    }
    return 0;
}

static int p_close(void *ud, void *fh, int flush)
{
    if (flush)
        step();
    PosixFile *f = (PosixFile *)fh;
    int rc = 0;
    (void)ud;
    if (flush && fsync(f->fd - 1))
        rc = AFV_E_SYNC_LOCAL;
    if (close(f->fd - 1))
        rc = AFV_E_SYNC_LOCAL;
    pthread_mutex_lock(&files_mu);
    f->fd = 0;
    pthread_mutex_unlock(&files_mu);
    return rc;
}

static int p_size(void *ud, const char *path, uint64_t *out)
{
    struct stat st;
    (void)ud;
    if (stat(path, &st) || !S_ISREG(st.st_mode))
        return AFV_E_SYNC_LOCAL;
    *out = (uint64_t)st.st_size;
    return 0;
}

static int p_rename(void *ud, const char *from, const char *to)
{
    step();
    struct stat st;
    (void)ud;
    if (!stat(to, &st)) /* as the Vita's file system: the target must not exist */
        return AFV_E_SYNC_LOCAL;
    return rename(from, to) ? AFV_E_SYNC_LOCAL : 0;
}

static int p_remove(void *ud, const char *path)
{
    step();
    (void)ud;
    return unlink(path) && errno != ENOENT ? AFV_E_SYNC_LOCAL : 0;
}

/* The storage holding path: its directory's entries to the disk (the Vita's sceIoSync is the
 * device's; this is the host's nearest). */
static int p_sync(void *ud, const char *path)
{
    step();
    char dir[1024];
    struct stat st;
    const char *slash;
    int fd, rc;
    (void)ud;
    if (!stat(path, &st) && S_ISDIR(st.st_mode)) {
        snprintf(dir, sizeof(dir), "%s", path);
    } else {
        slash = strrchr(path, '/');
        snprintf(dir, sizeof(dir), "%.*s", slash ? (int)(slash - path) : 1, slash ? path : ".");
    }
    if ((fd = open(dir[0] ? dir : "/", O_RDONLY | O_DIRECTORY)) < 0)
        return AFV_E_SYNC_LOCAL;
    rc = fsync(fd) ? AFV_E_SYNC_LOCAL : 0;
    close(fd);
    return rc;
}

static int p_list(void *ud, const char *dir, int (*fn)(void *ctx, const char *name, int is_dir), void *ctx)
{
    DIR *d = opendir(dir);
    struct dirent *e;
    int rc = 0;
    (void)ud;
    if (!d)
        return errno == ENOENT ? 0 : AFV_E_SYNC_LOCAL;
    while (!rc && (e = readdir(d))) {
        char path[1024];
        struct stat st;
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
        snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
        if (stat(path, &st))
            continue;
        rc = fn(ctx, e->d_name, S_ISDIR(st.st_mode));
    }
    closedir(d);
    return rc < 0 ? rc : 0;
}

static int p_seek(void *ud, void *fh, uint64_t off)
{
    PosixFile *f = (PosixFile *)fh;
    (void)ud;
    return lseek(f->fd - 1, (off_t)off, SEEK_SET) == (off_t)off ? 0 : AFV_E_SYNC_LOCAL;
}

static void p_sleep_ms(void *ud, unsigned ms)
{
    struct timespec t;
    (void)ud;
    t.tv_sec = ms / 1000;
    t.tv_nsec = (long)(ms % 1000) * 1000000L;
    while (nanosleep(&t, &t) && errno == EINTR)
        ;
}

static int p_rmdir(void *ud, const char *dir)
{
    (void)ud;
    return rmdir(dir) && errno != ENOENT ? AFV_E_SYNC_LOCAL : 0;
}

static int p_mkdir(void *ud, const char *dir)
{
    (void)ud;
    return mkdir(dir, 0755) && errno != EEXIST ? AFV_E_SYNC_LOCAL : 0;
}

void afv_fs_posix(AfvFs *fs)
{
    memset(fs, 0, sizeof(*fs));
    if (getenv("AFV_KILL_AT"))
        kill_at = atol(getenv("AFV_KILL_AT"));
    fs->open = p_open;
    fs->read = p_read;
    fs->write = p_write;
    fs->close = p_close;
    fs->size = p_size;
    fs->rename = p_rename;
    fs->remove = p_remove;
    fs->sync = p_sync;
    fs->list = p_list;
    fs->mkdir = p_mkdir;
    fs->seek = p_seek;
    fs->sleep_ms = p_sleep_ms;
    fs->rmdir = p_rmdir;
}
