#include "selftest.h"

#include <psp2/io/dirent.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/sysmem.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "applog.h"
#include "counts.h"
#include "engine.h"
#include "errors.h"
#include "paths.h"

#define MISSING ((int)0x80010002u) /* ENOENT */
#define EXISTS ((int)0x80010011u)  /* EEXIST */

static const char *const engine_names[AFV_SELF_STEPS] = {
    [AFV_SELF_TLS] = "TLS", [AFV_SELF_ROOTS] = "Roots", [AFV_SELF_COLLECTION] = "Collection",
    [AFV_SELF_INBOX] = "Inbox dry run", [AFV_SELF_INDEX] = "Index dry run"};

static void add(AfvSelftest *t, const char *name, int ok, const char *fmt, ...) __attribute__((format(printf, 4, 5)));
static void add(AfvSelftest *t, const char *name, int ok, const char *fmt, ...)
{
    AfvSelftestLine *l;
    va_list ap;
    if (t->n >= AFV_SELFTEST_LINES)
        return;
    l = &t->line[t->n++];
    l->ok = ok;
    snprintf(l->name, sizeof(l->name), "%s", name);
    va_start(ap, fmt);
    vsnprintf(l->text, sizeof(l->text), fmt, ap);
    va_end(ap);
    t->failed += !ok;
    afv_log("self-test: %s %s: %s", ok ? "PASS" : "FAIL", l->name, l->text);
}

/* 1: dir is a folder; 0: not there; -1: something else is in its place, or it cannot be read. */
static int folder(const char *dir)
{
    SceIoStat st;
    int rc;
    memset(&st, 0, sizeof(st));
    rc = sceIoGetstat(dir, &st);
    if (rc == MISSING)
        return 0;
    return rc >= 0 && SCE_S_ISDIR(st.st_mode) ? 1 : -1;
}

/* A probe file written, read back and removed in dir: 0, or the failing call's code. */
static int probe(const char *dir)
{
    char path[160], back[16];
    static const char text[] = "afv self-test";
    SceUID fd;
    int rc, n;
    snprintf(path, sizeof(path), "%s/selftest.probe", dir);
    if ((fd = sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666)) < 0)
        return fd;
    n = sceIoWrite(fd, text, sizeof(text) - 1);
    rc = sceIoClose(fd);
    if (n != (int)sizeof(text) - 1)
        rc = n < 0 ? n : -1;
    if (rc >= 0 && (fd = sceIoOpen(path, SCE_O_RDONLY, 0)) >= 0) {
        n = sceIoRead(fd, back, sizeof(back));
        sceIoClose(fd);
        if (n != (int)sizeof(text) - 1 || memcmp(back, text, sizeof(text) - 1))
            rc = -1;
    } else if (rc >= 0)
        rc = fd;
    n = sceIoRemove(path);
    return rc < 0 ? rc : n < 0 ? n : 0;
}

static void storage(AfvSelftest *t)
{
    int root = probe(AFV_APP_ROOT), priv = folder(AFV_APP_PRIVATE) == 1 ? probe(AFV_APP_PRIVATE) : -1;
    int in = folder(AFV_APP_INBOX), out = folder(AFV_APP_OUTBOX);
    int ok = root == 0 && priv == 0 && in >= 0 && out >= 0;
    if (ok)
        add(t, "Storage", 1, "ux0:data/Anki_for_vita/ and private/ can be written; inbox/ %s, outbox/ %s.",
            in ? "is there" : "is not there yet", out ? "is there" : "is not there yet");
    else if (root)
        add(t, "Storage", 0, "ux0:data/Anki_for_vita/ cannot be written (0x%08X).", (unsigned)root);
    else if (priv)
        add(t, "Storage", 0, "private/ is missing or cannot be written (0x%08X).", (unsigned)priv);
    else
        add(t, "Storage", 0, "Something that is not a folder is in the place of %s.", in < 0 ? "inbox/" : "outbox/");
}

static void memory(AfvSelftest *t)
{
    SceKernelFreeMemorySizeInfo m;
    int rc;
    memset(&m, 0, sizeof(m));
    m.size = sizeof(m);
    rc = sceKernelGetFreeMemorySize(&m);
    if (rc < 0) {
        add(t, "Memory", 0, "sceKernelGetFreeMemorySize failed (0x%08X).", (unsigned)rc);
        return;
    }
    /* (with the self-test's block taken; the engine's own heap is newlib's, inside the app's) */
    add(t, "Memory", 1, "Free: %d KB main, %d KB CDRAM, %d KB phycont.", m.size_user / 1024, m.size_cdram / 1024,
        m.size_phycont / 1024);
}

int afv_selftest_run(AfvArena *a, AfvSelftest *out, int (*stopped)(void *ud), void (*progress)(void *ud, int done),
                     void *ud)
{
    memset(out, 0, sizeof(*out));
    afv_log("self-test: start");
    storage(out);
    for (int step = 0; step < AFV_SELF_STEPS; step++) {
        char line[200];
        int rc;
        if (progress)
            progress(ud, out->n);
        if (stopped && stopped(ud))
            return AFV_E_CANCELLED;
        line[0] = '\0';
        rc = afv_sync_self_test(a, step, AFV_SELFTEST_TLS_HOST, NULL, line, sizeof(line));
        add(out, engine_names[step], rc == 0, "%s", line[0] ? line : rc == 0 ? "Passed." : "Failed.");
    }
    if (progress)
        progress(ud, out->n);
    memory(out);
    afv_log("self-test: %d of %d passed", out->n - out->failed, out->n);
    return 0;
}

/* ---------------- Export logs ---------------- */

static int write_all(const char *path, const char *data, size_t n)
{
    SceUID fd = sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    int rc = 0, c;
    if (fd < 0)
        return fd;
    while (n && rc >= 0) {
        int k = sceIoWrite(fd, data, (SceSize)(n > 65536 ? 65536 : n));
        if (k <= 0)
            rc = k < 0 ? k : -1;
        else {
            data += k;
            n -= (size_t)k;
        }
    }
    c = sceIoClose(fd);
    return rc < 0 ? rc : c < 0 ? c : 0;
}

/* from into to (an absent source: 1, nothing written); 0, or the failing call's code */
static int copy(const char *from, const char *to)
{
    static char buf[16384];
    SceUID in = sceIoOpen(from, SCE_O_RDONLY, 0), out;
    int rc = 0, n;
    if (in == MISSING) {
        sceIoRemove(to); /* (an earlier export's copy goes) */
        return 1;
    }
    if (in < 0)
        return in;
    if ((out = sceIoOpen(to, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666)) < 0) {
        sceIoClose(in);
        return out;
    }
    while ((n = sceIoRead(in, buf, sizeof(buf))) > 0)
        if (sceIoWrite(out, buf, (SceSize)n) != n) {
            rc = -1;
            break;
        }
    if (n < 0)
        rc = n;
    sceIoClose(in);
    n = sceIoClose(out);
    return rc < 0 ? rc : n < 0 ? n : 0;
}

int afv_selftest_export(const AfvSelftest *last, char *msg, size_t cap)
{
    static char text[8192];
    static const struct { const char *from, *to; } files[] = {
        {AFV_APP_LOG, AFV_APP_EXPORT "/log.txt"},
        {AFV_APP_LOG_OLD, AFV_APP_EXPORT "/log.old.txt"},
        {AFV_APP_ROOT "/status.json", AFV_APP_EXPORT "/status.json"},
    };
    AfvCounts c;
    size_t n = 0;
    int rc = sceIoMkdir(AFV_APP_EXPORT, 0777), copied = 0;
    if (rc < 0 && rc != EXISTS && folder(AFV_APP_EXPORT) != 1) {
        snprintf(msg, cap, "ux0:data/Anki_for_vita/export/ cannot be made (0x%08X).", (unsigned)rc);
        return AFV_E_SYNC_LOCAL;
    }
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
        if ((rc = copy(files[i].from, files[i].to)) < 0) {
            snprintf(msg, cap, "%s could not be copied (0x%08X).", files[i].to + sizeof(AFV_APP_ROOT), (unsigned)rc);
            afv_log("export: %s rc=0x%08X", files[i].to + sizeof(AFV_APP_ROOT), (unsigned)rc);
            return AFV_E_SYNC_LOCAL;
        }
        copied += rc == 0;
    }
    /* the outbox, each client's results by status (names of apps only: no note, field or media name) */
    rc = afv_counts_read(&c, NULL, NULL, NULL);
    n = (size_t)snprintf(text, sizeof(text), "outbox and inbox, as the Inbox page counts them (rc=%d)\n", rc);
    for (int i = 0; i < c.clients && n < sizeof(text); i++)
        n += (size_t)snprintf(text + n, sizeof(text) - n,
                              "%s: %d waiting, %d added, %d not synced yet, %d duplicate, %d rejected, %d unreadable, "
                              "%d for a newer app\n",
                              c.c[i].name, c.c[i].waiting, c.c[i].added, c.c[i].unsynced, c.c[i].duplicate,
                              c.c[i].rejected, c.c[i].unreadable, c.c[i].unknown);
    if (c.more_clients && n < sizeof(text))
        n += (size_t)snprintf(text + n, sizeof(text) - n, "and %d more apps\n", c.more_clients);
    if (n >= sizeof(text))
        n = sizeof(text) - 1;
    if ((rc = write_all(AFV_APP_EXPORT "/outbox.txt", text, n)) < 0) {
        snprintf(msg, cap, "export/outbox.txt could not be written (0x%08X).", (unsigned)rc);
        return AFV_E_SYNC_LOCAL;
    }
    n = 0;
    if (!last || !last->n)
        n = (size_t)snprintf(text, sizeof(text), "no self-test run in this session\n");
    for (int i = 0; last && i < last->n && n < sizeof(text); i++)
        n += (size_t)snprintf(text + n, sizeof(text) - n, "%s %s: %s\n", last->line[i].ok ? "PASS" : "FAIL",
                              last->line[i].name, last->line[i].text);
    if (n >= sizeof(text))
        n = sizeof(text) - 1;
    if ((rc = write_all(AFV_APP_EXPORT "/selftest.txt", text, n)) < 0) {
        snprintf(msg, cap, "export/selftest.txt could not be written (0x%08X).", (unsigned)rc);
        return AFV_E_SYNC_LOCAL;
    }
    sceIoSync("ux0:", 0);
    afv_log("export: %d logs and status copied, outbox and self-test written", copied);
    snprintf(msg, cap, "Exported to ux0:data/Anki_for_vita/export/: the log, status.json, the outbox's counts and "
             "the self-test.");
    return 0;
}
