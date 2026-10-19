/* Host-only SceIo: the app's paths are files under the current directory (each test's temporary
 * memory card), with the Vita's own behaviour where it differs from POSIX (a rename never replaces a
 * file that is there; errors as 0x8001xxxx) and the faults a test asks for (sdk.h AfvTestIo). */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
/* glibc's <sys/stat.h> maps these names to struct timespec members; SceIoStat has them as fields */
#undef st_atime
#undef st_mtime
#undef st_ctime

#include "sdk.h"

AfvTestIo afv_test_io;
static int written_fd[1024];

void afv_test_io_reset(void)
{
    memset(&afv_test_io, 0, sizeof(afv_test_io));
    memset(written_fd, 0, sizeof(written_fd));
}

static int native(int n) { return n < 0 ? (int)(0x80010000u | (unsigned)errno) : n; }
static int watched(const char *path) { return path && (!afv_test_io.watch || strstr(path, afv_test_io.watch)); }
static int ends_with(const char *s, const char *end)
{
    size_t n = strlen(s), k = strlen(end);
    return n >= k && !strcmp(s + n - k, end);
}

/* This mutating call fails: 1, and why is recorded. */
static int fails(const char *what)
{
    int n = ++afv_test_io.mutations;
    if ((afv_test_io.fail_at && n == afv_test_io.fail_at) || (afv_test_io.dead_from && n >= afv_test_io.dead_from)) {
        snprintf(afv_test_io.last_failed, sizeof(afv_test_io.last_failed), "%s", what);
        afv_test_io.last_failed_op = n;
        return 1;
    }
    return 0;
}

SceUID sceIoOpen(const char *path, int flags, int mode)
{
    int f = 0, fd;
    int writing = (flags & SCE_O_WRONLY) != 0;
    if (writing && watched(path) && fails("open"))
        return (int)AFV_TEST_EIO;
    if (!writing && afv_test_io.fail_open_read && strstr(path, afv_test_io.fail_open_read))
        return (int)AFV_TEST_EIO;
    if ((flags & SCE_O_RDWR) == SCE_O_RDWR)
        f = O_RDWR;
    else if (flags & SCE_O_WRONLY)
        f = O_WRONLY;
    else
        f = O_RDONLY;
    if (flags & SCE_O_APPEND)
        f |= O_APPEND;
    if (flags & SCE_O_CREAT)
        f |= O_CREAT;
    if (flags & SCE_O_TRUNC)
        f |= O_TRUNC;
    afv_test_io.opens++;
    fd = native(open(path, f, mode));
    if (fd >= 0 && fd < 1024) {
        written_fd[fd] = writing && watched(path);
        afv_test_io.writes_opened += writing;
    }
    return fd;
}

int sceIoClose(SceUID fd)
{
    int was = fd >= 0 && fd < 1024 && written_fd[fd];
    if (was)
        written_fd[fd] = 0;
    if (was && fails("close")) {
        close(fd);
        return (int)AFV_TEST_EIO;
    }
    return native(close(fd));
}

int sceIoRead(SceUID fd, void *data, SceSize size) { return native((int)read(fd, data, size)); }

int sceIoWrite(SceUID fd, const void *data, SceSize size)
{
    if (fd >= 0 && fd < 1024 && written_fd[fd] && fails("write")) {
        if (afv_test_io.dead_from && size > 1) /* the power went during the write: half of it is there */
            (void)!write(fd, data, size / 2);
        return (int)AFV_TEST_EIO;
    }
    return native((int)write(fd, data, size));
}

SceOff sceIoLseek(SceUID fd, SceOff offset, int whence)
{
    off_t r = lseek(fd, (off_t)offset, whence == SCE_SEEK_END ? SEEK_END : whence == SCE_SEEK_CUR ? SEEK_CUR : SEEK_SET);
    return r < 0 ? (SceOff)native(-1) : (SceOff)r;
}

int sceIoMkdir(const char *path, int mode) { return native(mkdir(path, (mode_t)mode)); }

int sceIoRmdir(const char *path) { return native(rmdir(path)); }

static void date_of(time_t t, SceDateTime *d)
{
    struct tm tm;
    gmtime_r(&t, &tm);
    d->year = (unsigned short)(tm.tm_year + 1900);
    d->month = (unsigned short)(tm.tm_mon + 1);
    d->day = (unsigned short)tm.tm_mday;
    d->hour = (unsigned short)tm.tm_hour;
    d->minute = (unsigned short)tm.tm_min;
    d->second = (unsigned short)tm.tm_sec;
    d->microsecond = 0;
}

int sceIoGetstat(const char *path, SceIoStat *st)
{
    struct stat s;
    if (stat(path, &s))
        return native(-1);
    memset(st, 0, sizeof(*st));
    st->st_mode = S_ISDIR(s.st_mode) ? SCE_S_IFDIR : S_ISREG(s.st_mode) ? SCE_S_IFREG : 0;
    st->st_size = (SceOff)s.st_size;
    date_of(s.st_mtim.tv_sec, &st->st_mtime);
    date_of(s.st_ctim.tv_sec, &st->st_ctime);
    date_of(s.st_atim.tv_sec, &st->st_atime);
    return 0;
}

int sceIoRename(const char *from, const char *to)
{
    struct stat s;
    if (watched(from) && fails("rename"))
        return (int)AFV_TEST_EIO;
    if (!stat(to, &s)) /* the Vita's: an existing file is not replaced */
        return (int)AFV_TEST_EEXIST;
    return native(rename(from, to));
}

int sceIoRemove(const char *path)
{
    if (watched(path)) {
        int targeted = afv_test_io.fail_remove && ends_with(path, afv_test_io.fail_remove);
        if (fails("remove") || targeted) {
            if (targeted)
                snprintf(afv_test_io.last_failed, sizeof(afv_test_io.last_failed), "remove %s", afv_test_io.fail_remove);
            return (int)AFV_TEST_EIO;
        }
    }
    return native(unlink(path));
}

int sceIoSync(const char *device, unsigned flag)
{
    (void)device;
    (void)flag;
    afv_test_io.syncs++;
    return fails("sync") || afv_test_io.fail_sync ? (int)AFV_TEST_EIO : 0;
}

int sceIoSyncByFd(SceUID fd, int flag)
{
    (void)flag;
    if (fd >= 0 && fd < 1024 && written_fd[fd] && fails("flush"))
        return (int)AFV_TEST_EIO;
    return native(fsync(fd));
}

static DIR *dirs[8];
static char dir_paths[8][512];

SceUID sceIoDopen(const char *path)
{
    if (afv_test_io.fail_dopen && strstr(path, afv_test_io.fail_dopen))
        return (int)AFV_TEST_EIO;
    for (int i = 0; i < 8; i++)
        if (!dirs[i]) {
            if (!(dirs[i] = opendir(path)))
                return native(-1);
            snprintf(dir_paths[i], sizeof(dir_paths[i]), "%s", path);
            return 0x300 + i;
        }
    return (int)AFV_TEST_EMFILE;
}

int sceIoDread(SceUID fd, SceIoDirent *ent)
{
    struct dirent *e;
    char path[1024];
    int i = fd - 0x300;
    if (i < 0 || i >= 8 || !dirs[i])
        return (int)AFV_TEST_EBADF;
    if (afv_test_io.fail_dread && strstr(dir_paths[i], afv_test_io.fail_dread))
        return (int)AFV_TEST_EIO;
    do
        e = readdir(dirs[i]);
    while (e && (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")));
    if (!e)
        return 0;
    memset(ent, 0, sizeof(*ent));
    snprintf(ent->d_name, sizeof(ent->d_name), "%s", e->d_name);
    snprintf(path, sizeof(path), "%s/%s", dir_paths[i], e->d_name);
    if (sceIoGetstat(path, &ent->d_stat) < 0)
        memset(&ent->d_stat, 0, sizeof(ent->d_stat));
    afv_test_io.dreads++;
    return 1;
}

int sceIoDclose(SceUID fd)
{
    int i = fd - 0x300, rc;
    if (i < 0 || i >= 8 || !dirs[i])
        return (int)AFV_TEST_EBADF;
    rc = closedir(dirs[i]);
    dirs[i] = NULL;
    return rc;
}
