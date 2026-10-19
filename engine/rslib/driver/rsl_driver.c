/* rsl_driver: a small C program on the bridge's C ABI (include/afv_rslib.h), the "device" in
 * engine/rslib's host tests and the C side of the Vita link (vita_main.c calls run_driver).
 *
 *   rsl_driver [OPTIONS] COMMAND [ARGS]
 *     --col PATH          the collection (default ./collection.anki2); media in PATH's
 *                         directory as collection.media/ and collection.mdb, as the app would
 *     --endpoint URL      the sync server (https://localhost:PORT/ in the tests)
 *     --ca PEM            extra trusted roots (the test server's CA)
 *     --no-builtin-roots  trust only --ca
 *     --hkey-file F       where login stores the host key (default COL.hkey), mode 0600
 *     --cancel-after N    cancel at the Nth progress callback (the interrupted-sync tests)
 *     --cancel-kind K     count only callbacks of that kind (1 normal, 2 full, 3 media)
 *     --metrics           print the call's memory figures (stderr, one JSON line)
 *     --soft-heap MIB     SQLite's soft heap limit (it then frees cached pages to stay under it)
 *     --cache-kib K       the collection's SQLite page cache (rslib's own: 40 MiB)
 *   Commands: login USER (password from $RSL_PASSWORD) | sync [--media] | full-upload [--media]
 *     | full-download [--media] | media-sync | add-note NOTETYPE DECK GUID|- [--skip-dup]
 *     [--tags T] FIELD... | add-media FILE [NAME] | counts | open
 *
 * It prints results as JSON on stdout. It never prints the password or the host key; the tests
 * grep its output and the server log for both. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#ifndef __vita__
#include <dlfcn.h>
#include <sys/resource.h>
#endif

#include "afv_rslib.h"

#define MAX_FIELDS 32

static const char *g_col = "collection.anki2";
static const char *g_endpoint = NULL;
static const char *g_ca = NULL;
static const char *g_hkey_file = NULL;
static int g_no_builtin = 0;
static int g_cancel_after = -1;
static int g_cancel_kind = 0;
static int g_metrics = 0;
static long g_soft_heap_mib = 0;
static long g_cache_kib = 0;
static int g_calls = 0;
static rsl_progress g_last;

static int on_progress(void *user, const rsl_progress *p)
{
    (void)user;
    g_last = *p;
    if (g_cancel_kind && p->kind != g_cancel_kind)
        return 0;
    g_calls++;
    if (g_cancel_after >= 0 && g_calls >= g_cancel_after) {
        fprintf(stderr, "rsl_driver: cancelling at progress call %d (kind %d, %llu/%llu bytes)\n", g_calls, p->kind,
                (unsigned long long)p->transferred, (unsigned long long)p->total);
        return 1;
    }
    return 0;
}

/* ---- memory figures (host) ---- */
typedef void (*hc_stats_fn)(uint64_t *, uint64_t *);
typedef void (*hc_reset_fn)(void);
static hc_stats_fn hc_stats;
static hc_reset_fn hc_reset;

static long vm_kib(const char *key)
{
#ifdef __vita__
    (void)key;
    return -1;
#else
    FILE *f = fopen("/proc/self/status", "r");
    char line[256];
    long v = -1;
    size_t n = strlen(key);
    if (!f)
        return -1;
    while (fgets(line, sizeof line, f))
        if (!strncmp(line, key, n) && line[n] == ':') {
            v = strtol(line + n + 1, NULL, 10);
            break;
        }
    fclose(f);
    return v;
#endif
}

struct mem_mark {
    uint64_t rust_cur, rust_peak, all_cur, all_peak;
    int64_t sql_cur, sql_hi;
    long rss_kib, hwm_kib;
};

static void mem_reset(void)
{
    rsl_heap_reset_peak();
    rsl_sqlite_mem(NULL, NULL, 1);
    if (hc_reset)
        hc_reset();
}

static void mem_read(struct mem_mark *m)
{
    memset(m, 0, sizeof *m);
    rsl_heap_stats(&m->rust_cur, &m->rust_peak);
    rsl_sqlite_mem(&m->sql_cur, &m->sql_hi, 0);
    if (hc_stats)
        hc_stats(&m->all_cur, &m->all_peak);
    m->rss_kib = vm_kib("VmRSS");
    m->hwm_kib = vm_kib("VmHWM");
}

/* ---- helpers ---- */
static int die_ctx(rsl_ctx *ctx, const char *what, int rc)
{
    char msg[1024];
    rsl_last_error(ctx, msg, sizeof msg);
    printf("{\"op\":\"%s\",\"rc\":%d,\"error\":\"", what, rc);
    for (const char *p = msg; *p; p++) {
        if (*p == '"' || *p == '\\')
            putchar('\\');
        putchar(*p == '\n' ? ' ' : *p);
    }
    printf("\"}\n");
    return rc == RSL_E_CANCELLED ? 4 : rc == RSL_E_AUTH ? 5 : rc == RSL_E_TLS ? 6 : 1;
}

static char *read_file(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = malloc((size_t)n + 1);
    if (!buf || fread(buf, 1, (size_t)n, f) != (size_t)n) {
        fclose(f);
        free(buf);
        return NULL;
    }
    fclose(f);
    buf[n] = 0;
    *len = (size_t)n;
    return buf;
}

static int load_hkey(char *out, size_t len)
{
    size_t n;
    char *k = read_file(g_hkey_file, &n);
    if (!k)
        return -1;
    while (n && (k[n - 1] == '\n' || k[n - 1] == '\r'))
        k[--n] = 0;
    if (n + 1 > len) {
        free(k);
        return -1;
    }
    memcpy(out, k, n + 1);
    memset(k, 0, n);
    free(k);
    return 0;
}

static int save_hkey(const char *hkey)
{
    char tmp[1024];
    snprintf(tmp, sizeof tmp, "%s.tmp", g_hkey_file);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0)
        return -1;
    size_t n = strlen(hkey);
    int ok = write(fd, hkey, n) == (ssize_t)n && fsync(fd) == 0;
    close(fd);
    if (!ok || rename(tmp, g_hkey_file) != 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

static void dirname_of(const char *path, char *out, size_t len)
{
    snprintf(out, len, "%s", path);
    char *slash = strrchr(out, '/');
    if (slash)
        *slash = 0;
    else
        snprintf(out, len, ".");
}

static double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

int run_driver(int argc, char **argv)
{
    int i = 1;
    for (; i < argc && argv[i][0] == '-' && argv[i][1] == '-'; i++) {
        const char *o = argv[i];
        if (!strcmp(o, "--col") && i + 1 < argc)
            g_col = argv[++i];
        else if (!strcmp(o, "--endpoint") && i + 1 < argc)
            g_endpoint = argv[++i];
        else if (!strcmp(o, "--ca") && i + 1 < argc)
            g_ca = argv[++i];
        else if (!strcmp(o, "--hkey-file") && i + 1 < argc)
            g_hkey_file = argv[++i];
        else if (!strcmp(o, "--cancel-after") && i + 1 < argc)
            g_cancel_after = atoi(argv[++i]);
        else if (!strcmp(o, "--cancel-kind") && i + 1 < argc)
            g_cancel_kind = atoi(argv[++i]);
        else if (!strcmp(o, "--no-builtin-roots"))
            g_no_builtin = 1;
        else if (!strcmp(o, "--metrics"))
            g_metrics = 1;
        else if (!strcmp(o, "--soft-heap") && i + 1 < argc)
            g_soft_heap_mib = atol(argv[++i]);
        else if (!strcmp(o, "--cache-kib") && i + 1 < argc)
            g_cache_kib = atol(argv[++i]);
        else {
            fprintf(stderr, "rsl_driver: unknown option %s\n", o);
            return 2;
        }
    }
    if (i >= argc) {
        fprintf(stderr, "rsl_driver: no command (see the top of rsl_driver.c)\n");
        return 2;
    }
    const char *cmd = argv[i++];
    static char hkey_path[1024], dir[1024], media[1100], mdb[1100];
    if (!g_hkey_file) {
        snprintf(hkey_path, sizeof hkey_path, "%s.hkey", g_col);
        g_hkey_file = hkey_path;
    }
    dirname_of(g_col, dir, sizeof dir);
    snprintf(media, sizeof media, "%s/collection.media", dir);
    snprintf(mdb, sizeof mdb, "%s/collection.mdb", dir);
#ifndef __vita__
    hc_stats = (hc_stats_fn)dlsym(RTLD_DEFAULT, "heapcount_stats");
    hc_reset = (hc_reset_fn)dlsym(RTLD_DEFAULT, "heapcount_reset_peak");
#endif

    struct mem_mark m0, m1, m2;
    mem_read(&m0);
    rsl_config cfg = {sizeof cfg, g_no_builtin ? RSL_TLS_NO_BUILTIN_ROOTS : 0, g_ca, 0, (uint32_t)g_cache_kib,
                      (uint32_t)(g_soft_heap_mib * 1024)};
    char err[512];
    rsl_ctx *ctx = rsl_new(&cfg, err, sizeof err);
    if (!ctx) {
        printf("{\"op\":\"new\",\"rc\":-1,\"error\":\"%s\"}\n", err);
        return 1;
    }
    int rc = rsl_open(ctx, g_col, media, mdb);
    if (rc)
        return die_ctx(ctx, "open", rc);
    mem_read(&m1);
    mem_reset();
    double t0 = now_s();
    int status = 0;
    char hkey[256] = "";
    rsl_auth auth = {g_endpoint, hkey};
    int needs_auth = strcmp(cmd, "login") && strcmp(cmd, "add-note") && strcmp(cmd, "add-media") &&
                     strcmp(cmd, "counts") && strcmp(cmd, "open");
    if (needs_auth) {
        if (!g_endpoint) {
            fprintf(stderr, "rsl_driver: --endpoint is required\n");
            return 2;
        }
        if (load_hkey(hkey, sizeof hkey) != 0) {
            printf("{\"op\":\"%s\",\"rc\":-3,\"error\":\"not signed in (no %s)\"}\n", cmd, g_hkey_file);
            return 5;
        }
    }

    if (!strcmp(cmd, "login")) {
        const char *pass = getenv("RSL_PASSWORD");
        if (i >= argc || !pass || !g_endpoint) {
            fprintf(stderr, "rsl_driver: login USER, with --endpoint and $RSL_PASSWORD\n");
            return 2;
        }
        rc = rsl_login(ctx, g_endpoint, argv[i], pass, hkey, sizeof hkey, on_progress, NULL);
        if (rc)
            status = die_ctx(ctx, "login", rc);
        else if (save_hkey(hkey) != 0) {
            printf("{\"op\":\"login\",\"rc\":-14,\"error\":\"cannot store the host key\"}\n");
            status = 1;
        } else
            printf("{\"op\":\"login\",\"rc\":0,\"hkey_bytes\":%zu}\n", strlen(hkey));
    } else if (!strcmp(cmd, "sync")) {
        uint32_t flags = (i < argc && !strcmp(argv[i], "--media")) ? RSL_SYNC_MEDIA : 0;
        rsl_sync_out out;
        memset(&out, 0, sizeof out);
        rc = rsl_sync(ctx, &auth, flags, &out, on_progress, NULL);
        if (rc)
            status = die_ctx(ctx, "sync", rc);
        else {
            printf("{\"op\":\"sync\",\"rc\":0,\"required\":%d,\"upload_ok\":%d,\"download_ok\":%d,\"new_endpoint\":\"%s\"}\n",
                   out.required, out.upload_ok, out.download_ok, out.new_endpoint);
            if (out.required == RSL_SYNC_FULL_REQUIRED)
                status = 3; /* as refclient.py: a full sync is needed */
        }
    } else if (!strcmp(cmd, "full-upload") || !strcmp(cmd, "full-download")) {
        uint32_t flags = (i < argc && !strcmp(argv[i], "--media")) ? RSL_SYNC_MEDIA : 0;
        int up = !strcmp(cmd, "full-upload");
        rc = rsl_full_sync(ctx, &auth, up, flags, on_progress, NULL);
        if (rc)
            status = die_ctx(ctx, cmd, rc);
        else
            printf("{\"op\":\"%s\",\"rc\":0,\"bytes\":%llu}\n", cmd, (unsigned long long)g_last.total);
    } else if (!strcmp(cmd, "media-sync")) {
        rc = rsl_media_sync(ctx, &auth, on_progress, NULL);
        if (rc)
            status = die_ctx(ctx, cmd, rc);
        else
            printf("{\"op\":\"media-sync\",\"rc\":0,\"downloaded\":%u,\"uploaded\":%u,\"removed\":%u}\n",
                   g_last.media_downloaded, g_last.media_uploaded, g_last.media_removed);
    } else if (!strcmp(cmd, "add-note")) {
        if (argc - i < 3) {
            fprintf(stderr, "rsl_driver: add-note NOTETYPE DECK GUID|- [--skip-dup] [--tags T] FIELD...\n");
            return 2;
        }
        rsl_note n;
        memset(&n, 0, sizeof n);
        n.notetype = argv[i++];
        n.deck = argv[i++];
        n.guid = strcmp(argv[i], "-") ? argv[i] : NULL;
        i++;
        uint32_t flags = 0;
        const char *fields[MAX_FIELDS];
        for (; i < argc; i++) {
            if (!strcmp(argv[i], "--skip-dup"))
                flags |= RSL_ADD_SKIP_FIRST_FIELD_DUPLICATE;
            else if (!strcmp(argv[i], "--tags") && i + 1 < argc)
                n.tags = argv[++i];
            else if (n.field_count < MAX_FIELDS)
                fields[n.field_count++] = argv[i];
        }
        n.fields = fields;
        int64_t nid = 0;
        int32_t dup = 0;
        rc = rsl_add_note(ctx, &n, flags, &nid, &dup);
        if (rc)
            status = die_ctx(ctx, cmd, rc);
        else
            printf("{\"op\":\"add-note\",\"rc\":0,\"note_id\":%lld,\"duplicate\":%d}\n", (long long)nid, dup);
    } else if (!strcmp(cmd, "add-media")) {
        if (i >= argc) {
            fprintf(stderr, "rsl_driver: add-media FILE [NAME]\n");
            return 2;
        }
        size_t len;
        char *data = read_file(argv[i], &len);
        if (!data) {
            fprintf(stderr, "rsl_driver: cannot read %s\n", argv[i]);
            return 2;
        }
        const char *name = i + 1 < argc ? argv[i + 1] : (strrchr(argv[i], '/') ? strrchr(argv[i], '/') + 1 : argv[i]);
        char final_name[256];
        rc = rsl_add_media(ctx, name, data, len, final_name, sizeof final_name);
        free(data);
        if (rc)
            status = die_ctx(ctx, cmd, rc);
        else
            printf("{\"op\":\"add-media\",\"rc\":0,\"name\":\"%s\",\"bytes\":%zu}\n", final_name, len);
    } else if (!strcmp(cmd, "counts") || !strcmp(cmd, "open")) {
        rsl_counts c;
        rc = rsl_get_counts(ctx, &c);
        if (rc)
            status = die_ctx(ctx, cmd, rc);
        else
            printf("{\"op\":\"counts\",\"rc\":0,\"notes\":%lld,\"cards\":%lld,\"revlog\":%lld,\"graves\":%lld,"
                   "\"decks\":%lld,\"notetypes\":%lld}\n",
                   (long long)c.notes, (long long)c.cards, (long long)c.revlog, (long long)c.graves,
                   (long long)c.decks, (long long)c.notetypes);
    } else {
        fprintf(stderr, "rsl_driver: unknown command %s\n", cmd);
        status = 2;
    }
    double t1 = now_s();
    mem_read(&m2);
    rc = rsl_close(ctx);
    if (rc && !status)
        status = die_ctx(ctx, "close", rc);
    rsl_free(ctx);
    memset(hkey, 0, sizeof hkey);
    if (g_metrics) {
        struct mem_mark m3;
        mem_read(&m3);
        /* *_before: in use after open, before the call; *_peak: the call's high-water mark */
        fprintf(stderr,
                "{\"metrics\":\"%s\",\"status\":%d,\"seconds\":%.3f,"
                "\"rust_heap_before\":%llu,\"rust_heap_peak\":%llu,"
                "\"all_heap_before\":%llu,\"all_heap_peak\":%llu,\"all_heap_after_close\":%llu,"
                "\"sqlite_before\":%lld,\"sqlite_peak\":%lld,"
                "\"rss_kib_start\":%ld,\"rss_kib_after_open\":%ld,\"rss_kib_end\":%ld,\"hwm_kib\":%ld}\n",
                cmd, status, t1 - t0, (unsigned long long)m1.rust_cur, (unsigned long long)m2.rust_peak,
                (unsigned long long)m1.all_cur, (unsigned long long)m2.all_peak, (unsigned long long)m3.all_cur,
                (long long)m1.sql_cur, (long long)m2.sql_hi, m0.rss_kib, m1.rss_kib, m2.rss_kib, m3.hwm_kib);
    }
    return status;
}

#ifndef RSL_DRIVER_NO_MAIN
int main(int argc, char **argv)
{
    return run_driver(argc, argv);
}
#endif
