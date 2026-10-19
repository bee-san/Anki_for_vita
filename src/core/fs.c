#include "fs.h"

#include <string.h>

#include "errors.h"
#include "port.h"

void afv_fs_dir_of(const char *path, char *out, size_t cap)
{
    const char *slash = strrchr(path, '/');
    size_t n = slash ? (size_t)(slash - path) : 0;
    if (n >= cap)
        n = cap - 1;
    memcpy(out, path, n);
    out[n] = '\0';
}

static int with_suffix(char *out, size_t cap, const char *path, const char *suffix)
{
    int n = afv_snprintf(out, cap, "%s%s", path, suffix);
    return n < 0 || (size_t)n >= cap ? AFV_E_TOO_LARGE : 0;
}

int afv_fs_read(const AfvFs *fs, AfvArena *a, const char *path, size_t max, int old_too, char **data, size_t *len)
{
    char old[AFV_PATH_MAX];
    const char *p = path;
    uint64_t size;
    size_t mark = afv_arena_mark(a), got = 0;
    void *fh;
    char *buf;
    int rc;
    if (fs->size(fs->ud, path, &size)) {
        if (!old_too || with_suffix(old, sizeof(old), path, ".old") || fs->size(fs->ud, old, &size))
            return AFV_FS_ABSENT;
        p = old; /* a replace stopped between its renames: the previous version */
    }
    if (size > max)
        return AFV_E_TOO_LARGE;
    if (!(buf = (char *)afv_arena_alloc(a, (size_t)size + 1)))
        return AFV_E_OOM;
    if ((rc = fs->open(fs->ud, p, 'r', &fh))) {
        afv_arena_release(a, mark);
        return rc;
    }
    while (got < size) {
        int k = fs->read(fs->ud, fh, buf + got, (size_t)size - got);
        if (k <= 0)
            break;
        got += (size_t)k;
    }
    {
        char extra;
        /* (a file that grew since its size was read is not this file) */
        if (got == size && fs->read(fs->ud, fh, &extra, 1) > 0)
            got = 0;
    }
    fs->close(fs->ud, fh, 0);
    if (got != size) {
        afv_arena_release(a, mark);
        return AFV_E_SYNC_LOCAL;
    }
    buf[got] = '\0';
    *data = buf;
    *len = got;
    return 0;
}

static int write_tmp(const AfvFs *fs, const char *tmp, const void *data, size_t len)
{
    void *fh;
    int rc, k;
    fs->remove(fs->ud, tmp);
    if ((rc = fs->open(fs->ud, tmp, 'w', &fh)))
        return rc;
    rc = len ? fs->write(fs->ud, fh, data, len) : 0;
    k = fs->close(fs->ud, fh, 1);
    if (!rc)
        rc = k;
    if (rc)
        fs->remove(fs->ud, tmp);
    return rc;
}

int afv_fs_write_new(const AfvFs *fs, const char *path, const void *data, size_t len)
{
    char tmp[AFV_PATH_MAX];
    int rc;
    if ((rc = with_suffix(tmp, sizeof(tmp), path, ".tmp")) || (rc = write_tmp(fs, tmp, data, len)))
        return rc;
    if ((rc = fs->rename(fs->ud, tmp, path))) {
        fs->remove(fs->ud, tmp);
        return rc;
    }
    return fs->sync(fs->ud, path);
}

int afv_fs_replace(const AfvFs *fs, const char *path, const void *data, size_t len)
{
    char tmp[AFV_PATH_MAX], old[AFV_PATH_MAX];
    uint64_t size;
    int rc, have;
    if ((rc = with_suffix(tmp, sizeof(tmp), path, ".tmp")) || (rc = with_suffix(old, sizeof(old), path, ".old")))
        return rc;
    /* a leftover of an earlier write, finished or undone first (docs/interface.md): <name> there, a
     * .old beside it is removed; <name> missing, .old is renamed back. When that fails the files stay
     * as they are (never the only copy removed) and the next write tries again. */
    have = fs->size(fs->ud, path, &size) == 0;
    if (!fs->size(fs->ud, old, &size)) {
        if ((rc = have ? fs->remove(fs->ud, old) : fs->rename(fs->ud, old, path)))
            return rc;
        have = 1;
    }
    if ((rc = write_tmp(fs, tmp, data, len)))  /* 1: <name>.tmp, flushed, closed */
        return rc;
    if (have && (rc = fs->rename(fs->ud, path, old))) /* 2: <name> -> <name>.old */
        return rc;                              /* (as they are: <name> and the .tmp) */
    if ((rc = fs->rename(fs->ud, tmp, path)))   /* 3: <name>.tmp -> <name> */
        return rc;                              /* (as they are: a reader reads the .old) */
    if ((rc = fs->sync(fs->ud, path)))
        return rc;
    fs->remove(fs->ud, old);                    /* 4: a failure leaves it to the next write */
    return 0;
}

int afv_fs_remove_all(const AfvFs *fs, const char *path)
{
    char tmp[AFV_PATH_MAX], old[AFV_PATH_MAX];
    int rc;
    if ((rc = with_suffix(tmp, sizeof(tmp), path, ".tmp")) || (rc = with_suffix(old, sizeof(old), path, ".old")))
        return rc;
    if (!(rc = fs->remove(fs->ud, path)) && !(rc = fs->remove(fs->ud, tmp)))
        rc = fs->remove(fs->ud, old);
    if (!rc)
        rc = fs->sync(fs->ud, path);
    return rc;
}

int afv_fs_read_shared(const AfvFs *fs, AfvArena *a, const char *path, size_t max, char **data, size_t *len)
{
    int rc = afv_fs_read(fs, a, path, max, 1, data, len);
    for (int i = 0; i < 3 && rc == AFV_FS_ABSENT && fs->sleep_ms; i++) {
        fs->sleep_ms(fs->ud, 100);
        rc = afv_fs_read(fs, a, path, max, 1, data, len);
    }
    return rc;
}
