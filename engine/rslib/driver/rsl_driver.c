/* rsl_driver: a small C program on the bridge's C ABI (include/afv_rslib.h, ABI 2), the "device" in
 * engine/rslib's host tests and the C side of the Vita link (vita_main.c calls run_driver).
 *
 *   rsl_driver [OPTIONS] COMMAND [ARGS]
 *     --col PATH          the collection (default ./collection.anki2); media in PATH's
 *                         directory as collection.media/ and collection.mdb, as the app would
 *     --endpoint URL      the sync server (https://localhost:PORT/ in the tests)
 *     --ca PEM            extra trusted roots (the test server's CA)
 *     --no-builtin-roots  trust only --ca
 *     --ca-host HOST      trust --ca for that host name only (rsl_config.extra_ca_host)
 *     --ca-bytes PEM      pass that file's bytes (rsl_config.extra_ca_pem_data) instead of its path
 *     --old-config        pass rsl_config's size as a caller built with afv_rslib 0.2.0's header
 *     --config-0.2.1      ... with afv_rslib 0.2.1's header
 *     --hkey-file F       where login stores the host key (default COL.hkey), mode 0600
 *     --cancel-after N    cancel at the Nth progress callback (the interrupted-sync tests)
 *     --cancel-kind K     count only callbacks of that kind (1 normal, 2 full, 3 media, 4 step)
 *     --metrics           print the call's memory figures (stderr, one JSON line)
 *     --soft-heap MIB     SQLite's soft heap limit (it then frees cached pages to stay under it)
 *     --cache-kib K       the collection's SQLite page cache (rslib's own: 40 MiB)
 *   Commands:
 *     login USER (password from $RSL_PASSWORD) | sync [--media] | full-upload [--media]
 *     | full-download [--media] | media-sync | counts | open | abi
 *     | add-note NOTETYPE|- DECK GUID|- [--skip-dup] [--tags T] [--ntid ID] [--created SECS] FIELD...
 *     | add-media FILE [NAME]
 *     | notetype-find ID NAME|-   (ID 0: by name only)       | notetype-get ID
 *     | notetypes                                             | notetype-add FILE.json
 *     | notes NTID [--stop-after N] [--out FILE]  (NTID 0: every note type; prints the count and an
 *       FNV-1a 64 digest of the lines "id<TAB>guid<TAB>flds<LF>"; --out writes those lines)
 *     | media-status NAME FILE | media-sha1 NAME | col-info | reenter
 *     | media-registered NAME   (whether the media database has the file the name finds)
 *     | tls-probe HOST PORT     (a TLS handshake only: rsl_tls_probe; HOST on this machine only)
 *     | nested                  (a call on a second context from inside a callback: refused)
 *     | roots                   (rsl_builtin_roots: the compiled-in roots' count and SHA-256)
 *
 * It prints results as JSON on stdout. It never prints the password or the host key; the tests
 * grep its output and the server log for both. Exit status: 0, 1 (an error), 2 (usage), 3 (a full
 * sync is required), 4 (cancelled), 5 (auth), 6 (TLS), 7 (not found), 8 (state). */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#ifndef __vita__
#include <dlfcn.h>
#endif

#include "afv_rslib.h"

#define MAX_FIELDS 32

static const char *g_col = "collection.anki2";
static const char *g_endpoint = NULL;
static const char *g_ca = NULL;
static const char *g_ca_host = NULL;
static int g_old_config = 0;
static const char *g_ca_bytes = NULL;
static const char *g_hkey_file = NULL;
static int g_no_builtin = 0;
static int g_cancel_after = -1;
static int g_cancel_kind = 0;
static int g_metrics = 0;
static long g_soft_heap_mib = 0;
static long g_cache_kib = 0;
static int g_calls = 0;
static rsl_progress g_last;
static char g_steps[32]; /* the steps the progress named, in order: "1,2" */

static int on_progress(void *user, const rsl_progress *p)
{
    (void)user;
    if (p->kind == RSL_PROGRESS_FULL || p->kind == RSL_PROGRESS_MEDIA || p->kind == RSL_PROGRESS_NORMAL)
        g_last = *p;
    if (p->kind == RSL_PROGRESS_STEP) {
        size_t n = strlen(g_steps);
        if (n + 4 < sizeof g_steps)
            snprintf(g_steps + n, sizeof g_steps - n, "%s%d", n ? "," : "", p->stage);
        fprintf(stderr, "rsl_driver: step %d\n", p->stage);
    }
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

/* s as a JSON string's contents (UTF-8 kept; quotes, backslashes and control characters escaped) */
static void json_str(FILE *f, const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"' || c == '\\')
            fprintf(f, "\\%c", c);
        else if (c < 0x20)
            fprintf(f, "\\u%04x", c);
        else
            fputc(c, f);
    }
}

/* field names joined by 0x1F as a JSON array */
static void json_names(FILE *f, const char *joined)
{
    fputc('[', f);
    for (const char *p = joined; *joined;) { /* an empty string: no names */
        const char *e = strchr(p, 0x1f);
        size_t n = e ? (size_t)(e - p) : strlen(p);
        fprintf(f, "%s\"", p == joined ? "" : ",");
        json_str(f, p, n);
        fputc('"', f);
        if (!e)
            break;
        p = e + 1;
    }
    fputc(']', f);
}

static int exit_for(int rc)
{
    switch (rc) {
    case RSL_E_CANCELLED: return 4;
    case RSL_E_AUTH: return 5;
    case RSL_E_TLS: return 6;
    case RSL_E_NOT_FOUND: return 7;
    case RSL_E_STATE: return 8;
    default: return 1;
    }
}

static int die_ctx(rsl_ctx *ctx, const char *what, int rc)
{
    char msg[1024];
    rsl_last_error(ctx, msg, sizeof msg);
    printf("{\"op\":\"%s\",\"rc\":%d,\"error\":\"", what, rc);
    json_str(stdout, msg, strlen(msg));
    printf("\"}\n");
    return exit_for(rc);
}

static char *read_file(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    long n = ftell(f);
    if (n < 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return NULL;
    }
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

/* AGENTS.md: test tools refuse any server that is not on this machine, and nothing ever talks to
 * AnkiWeb. The host driver takes only localhost, 127.0.0.1 or [::1] (or a *.localhost name); the
 * Vita build (a console test against a LAN server, later) refuses AnkiWeb's names. */
static int endpoint_allowed(const char *url)
{
    const char *p = strstr(url, "://");
    if (!p)
        return 1; /* not a URL: the bridge refuses it (RSL_E_ARG) */
    p += 3;
    size_t n = strcspn(p, "/?#");
    char host[256];
    if (n >= sizeof host)
        return 0;
    memcpy(host, p, n);
    host[n] = 0;
    char *at = strrchr(host, '@');
    char *h = at ? at + 1 : host;
    if (*h == '[') {
        char *e = strchr(h, ']');
        if (e)
            e[1] = 0;
    } else {
        char *colon = strchr(h, ':');
        if (colon)
            *colon = 0;
    }
    for (char *c = h; *c; c++)
        if (*c >= 'A' && *c <= 'Z')
            *c = (char)(*c - 'A' + 'a');
    size_t len = strlen(h);
    while (len && h[len - 1] == '.')
        h[--len] = 0;
    if (strstr(h, "ankiweb"))
        return 0;
#ifdef __vita__
    return 1;
#else
    if (!strcmp(h, "localhost") || !strcmp(h, "127.0.0.1") || !strcmp(h, "[::1]"))
        return 1;
    return len > 10 && !strcmp(h + len - 10, ".localhost");
#endif
}

static double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

/* ---- foreach callbacks ---- */

struct nt_list {
    int count;
};

static int on_notetype(void *u, int64_t id, const char *name, const char *field_names)
{
    struct nt_list *l = u;
    printf("%s{\"id\":%lld,\"name\":\"", l->count ? "," : "", (long long)id);
    json_str(stdout, name, strlen(name));
    printf("\",\"fields\":");
    json_names(stdout, field_names);
    printf("}");
    l->count++;
    return 0;
}

struct note_walk {
    uint64_t count, hash;
    long stop_after;
    FILE *out;
    rsl_ctx *ctx;
    int reenter_rc;
    rsl_ctx *nested_ctx;  /* nested: a second context, called from the callback */
    int nested_probe_rc;
    int nested_new_null;
};

static void fnv(uint64_t *h, const void *p, size_t n)
{
    const unsigned char *b = p;
    for (size_t i = 0; i < n; i++) {
        *h ^= b[i];
        *h *= 0x100000001b3ull;
    }
}

static int on_note(void *u, int64_t id, const char *guid, const char *flds, size_t flds_len)
{
    struct note_walk *w = u;
    char num[32];
    int n = snprintf(num, sizeof num, "%lld\t", (long long)id);
    fnv(&w->hash, num, (size_t)n);
    fnv(&w->hash, guid, strlen(guid));
    fnv(&w->hash, "\t", 1);
    fnv(&w->hash, flds, flds_len);
    fnv(&w->hash, "\n", 1);
    if (w->out) {
        fwrite(num, 1, (size_t)n, w->out);
        fprintf(w->out, "%s\t", guid);
        fwrite(flds, 1, flds_len, w->out);
        fputc('\n', w->out);
    }
    w->count++;
    if (w->nested_ctx) { /* nested: any bridge call from a callback is refused, on any context */
        rsl_tls_probe_out o;
        w->nested_probe_rc = rsl_tls_probe(w->nested_ctx, "127.0.0.1", 1, &o);
        rsl_config c0 = {sizeof c0, 0, NULL, 0, 0, 0, NULL, NULL, 0};
        char e[128];
        rsl_ctx *inner = rsl_new(&c0, e, sizeof e);
        w->nested_new_null = inner == NULL;
        if (inner)
            rsl_free(inner);
        rsl_free(w->nested_ctx); /* refused inside a callback: the context stays */
        return 1;
    }
    if (w->ctx) { /* reenter: a call from inside a callback must be refused, not run */
        rsl_counts c;
        w->reenter_rc = rsl_get_counts(w->ctx, &c);
        return 1;
    }
    return w->stop_after > 0 && (long)w->count >= w->stop_after;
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
        else if (!strcmp(o, "--ca-host") && i + 1 < argc)
            g_ca_host = argv[++i];
        else if (!strcmp(o, "--hkey-file") && i + 1 < argc)
            g_hkey_file = argv[++i];
        else if (!strcmp(o, "--cancel-after") && i + 1 < argc)
            g_cancel_after = atoi(argv[++i]);
        else if (!strcmp(o, "--cancel-kind") && i + 1 < argc)
            g_cancel_kind = atoi(argv[++i]);
        else if (!strcmp(o, "--no-builtin-roots"))
            g_no_builtin = 1;
        else if (!strcmp(o, "--old-config"))
            g_old_config = 1;
        else if (!strcmp(o, "--config-0.2.1"))
            g_old_config = 2;
        else if (!strcmp(o, "--ca-bytes") && i + 1 < argc)
            g_ca_bytes = argv[++i];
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
    if (g_endpoint && !endpoint_allowed(g_endpoint)) {
        fprintf(stderr, "rsl_driver: refusing a server that is not on this machine (test tools never talk to "
                        "AnkiWeb or any remote server)\n");
        return 2;
    }
    if (!strcmp(cmd, "tls-probe")) { /* the host checked before anything is made, as the endpoint */
        char url[300];
        if (argc - i < 2) {
            fprintf(stderr, "rsl_driver: tls-probe HOST PORT\n");
            return 2;
        }
        snprintf(url, sizeof url, "https://%s:%s/", argv[i], argv[i + 1]);
        long port = atol(argv[i + 1]);
        if (!endpoint_allowed(url) || port <= 0 || port > 65535) {
            fprintf(stderr, "rsl_driver: refusing a host that is not on this machine\n");
            return 2;
        }
    }
    if (!strcmp(cmd, "abi")) {
        printf("{\"op\":\"abi\",\"rc\":0,\"abi\":%d,\"header_abi\":%d,\"version\":\"%s\"}\n", rsl_abi_version(),
               RSL_ABI_VERSION, rsl_version());
        return rsl_abi_version() == RSL_ABI_VERSION ? 0 : 1;
    }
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
                      (uint32_t)(g_soft_heap_mib * 1024), g_ca_host, NULL, 0};
    char *ca_bytes = NULL;
    if (g_ca_bytes) {
        size_t n = 0;
        ca_bytes = read_file(g_ca_bytes, &n);
        if (!ca_bytes) {
            fprintf(stderr, "rsl_driver: cannot read %s\n", g_ca_bytes);
            return 2;
        }
        cfg.extra_ca_pem_data = ca_bytes;
        cfg.extra_ca_pem_len = n;
    }
    if (g_old_config == 1)
        cfg.size = (uint32_t)offsetof(rsl_config, extra_ca_host);
    else if (g_old_config == 2)
        cfg.size = (uint32_t)offsetof(rsl_config, extra_ca_pem_data);
    char err[512];
    rsl_ctx *ctx = rsl_new(&cfg, err, sizeof err);
    free(ca_bytes); /* the bridge keeps no pointer to it */
    if (!ctx) {
        printf("{\"op\":\"new\",\"rc\":-1,\"error\":\"");
        json_str(stdout, err, strlen(err));
        printf("\"}\n");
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
    static const char *const no_auth[] = {"login", "add-note", "add-media", "counts", "open", "notetype-find",
                                          "notetype-get", "notetypes", "notetype-add", "notes", "media-status",
                                          "media-sha1", "col-info", "reenter", "media-registered",
                                          "tls-probe", "nested", "roots", NULL};
    int needs_auth = 1;
    for (const char *const *c = no_auth; *c; c++)
        if (!strcmp(cmd, *c))
            needs_auth = 0;
    if (needs_auth) {
        if (!g_endpoint) {
            fprintf(stderr, "rsl_driver: --endpoint is required\n");
            return 2;
        }
        if (load_hkey(hkey, sizeof hkey) != 0) {
            printf("{\"op\":\"%s\",\"rc\":-3,\"error\":\"not signed in (no host key file)\"}\n", cmd);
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
            printf("{\"op\":\"sync\",\"rc\":0,\"required\":%d,\"upload_ok\":%d,\"download_ok\":%d,\"new_endpoint\":\"",
                   out.required, out.upload_ok, out.download_ok);
            json_str(stdout, out.new_endpoint, strlen(out.new_endpoint));
            printf("\",\"steps\":\"%s\"}\n", g_steps);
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
            printf("{\"op\":\"%s\",\"rc\":0,\"bytes\":%llu,\"steps\":\"%s\"}\n", cmd, (unsigned long long)g_last.total,
                   g_steps);
    } else if (!strcmp(cmd, "media-sync")) {
        rc = rsl_media_sync(ctx, &auth, on_progress, NULL);
        if (rc)
            status = die_ctx(ctx, cmd, rc);
        else
            printf("{\"op\":\"media-sync\",\"rc\":0,\"downloaded\":%u,\"uploaded\":%u,\"removed\":%u}\n",
                   g_last.media_downloaded, g_last.media_uploaded, g_last.media_removed);
    } else if (!strcmp(cmd, "add-note")) {
        if (argc - i < 3) {
            fprintf(stderr, "rsl_driver: add-note NOTETYPE|- DECK GUID|- [--skip-dup] [--tags T] [--ntid ID] "
                            "[--created SECS] FIELD...\n");
            return 2;
        }
        rsl_note n;
        memset(&n, 0, sizeof n);
        n.notetype = strcmp(argv[i], "-") ? argv[i] : NULL;
        i++;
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
            else if (!strcmp(argv[i], "--ntid") && i + 1 < argc)
                n.notetype_id = strtoll(argv[++i], NULL, 10);
            else if (!strcmp(argv[i], "--created") && i + 1 < argc)
                n.created = strtoll(argv[++i], NULL, 10);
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
        else {
            printf("{\"op\":\"add-media\",\"rc\":0,\"name\":\"");
            json_str(stdout, final_name, strlen(final_name));
            printf("\",\"bytes\":%zu}\n", len);
        }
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
    } else if (!strcmp(cmd, "notetype-find")) {
        if (argc - i < 2) {
            fprintf(stderr, "rsl_driver: notetype-find ID NAME|-\n");
            return 2;
        }
        int64_t id = 0;
        uint32_t count = 0;
        char names[4096];
        rc = rsl_notetype_find(ctx, strtoll(argv[i], NULL, 10), strcmp(argv[i + 1], "-") ? argv[i + 1] : NULL, &id,
                               names, sizeof names, &count);
        if (rc)
            status = die_ctx(ctx, cmd, rc);
        else {
            printf("{\"op\":\"notetype-find\",\"rc\":0,\"id\":%lld,\"field_count\":%u,\"fields\":", (long long)id, count);
            json_names(stdout, names);
            printf("}\n");
        }
    } else if (!strcmp(cmd, "notetype-get")) {
        if (i >= argc) {
            fprintf(stderr, "rsl_driver: notetype-get ID\n");
            return 2;
        }
        rsl_notetype_info nt;
        memset(&nt, 0, sizeof nt);
        rc = rsl_notetype_get(ctx, strtoll(argv[i], NULL, 10), &nt);
        if (rc)
            status = die_ctx(ctx, cmd, rc);
        else
            printf("{\"op\":\"notetype-get\",\"rc\":0,\"id\":%lld,\"kind\":%d,\"field_count\":%u,\"template_count\":%u,"
                   "\"sort_field\":%u,\"mtime\":%lld,\"usn\":%d}\n",
                   (long long)nt.id, nt.kind, nt.field_count, nt.template_count, nt.sort_field, (long long)nt.mtime_secs,
                   nt.usn);
    } else if (!strcmp(cmd, "notetypes")) {
        struct nt_list l = {0};
        printf("{\"op\":\"notetypes\",\"notetypes\":[");
        rc = rsl_notetypes_foreach(ctx, on_notetype, &l);
        printf("],\"rc\":%d,\"count\":%d}\n", rc, l.count);
        if (rc)
            status = exit_for(rc);
    } else if (!strcmp(cmd, "notetype-add")) {
        if (i >= argc) {
            fprintf(stderr, "rsl_driver: notetype-add FILE.json\n");
            return 2;
        }
        size_t len;
        char *json = read_file(argv[i], &len);
        if (!json) {
            fprintf(stderr, "rsl_driver: cannot read %s\n", argv[i]);
            return 2;
        }
        int64_t id = 0;
        rc = rsl_notetype_add_schema11(ctx, json, len, &id);
        free(json);
        if (rc)
            status = die_ctx(ctx, cmd, rc);
        else
            printf("{\"op\":\"notetype-add\",\"rc\":0,\"id\":%lld}\n", (long long)id);
    } else if (!strcmp(cmd, "notes") || !strcmp(cmd, "reenter")) {
        struct note_walk w = {0, 0xcbf29ce484222325ull, 0, NULL, NULL, 0, NULL, 0, 0};
        int64_t ntid = i < argc ? strtoll(argv[i++], NULL, 10) : 0;
        for (; i < argc; i++) {
            if (!strcmp(argv[i], "--stop-after") && i + 1 < argc)
                w.stop_after = atol(argv[++i]);
            else if (!strcmp(argv[i], "--out") && i + 1 < argc) {
                w.out = fopen(argv[++i], "wb");
                if (!w.out) {
                    fprintf(stderr, "rsl_driver: cannot write %s\n", argv[i]);
                    return 2;
                }
            }
        }
        if (!strcmp(cmd, "reenter"))
            w.ctx = ctx;
        rc = rsl_notes_foreach(ctx, ntid, on_note, &w);
        if (w.out)
            fclose(w.out);
        if (!strcmp(cmd, "reenter")) {
            /* the walk stops at its first note (RSL_E_CANCELLED); the call made inside it got RSL_E_STATE */
            printf("{\"op\":\"reenter\",\"rc\":%d,\"inner_rc\":%d,\"notes\":%llu}\n", rc, w.reenter_rc,
                   (unsigned long long)w.count);
            status = (rc == RSL_E_CANCELLED && w.reenter_rc == RSL_E_STATE) ? 0 : 1;
        } else {
            char msg[256] = "";
            if (rc)
                rsl_last_error(ctx, msg, sizeof msg);
            printf("{\"op\":\"notes\",\"rc\":%d,\"count\":%llu,\"digest\":\"%016llx\",\"error\":\"", rc,
                   (unsigned long long)w.count, (unsigned long long)w.hash);
            json_str(stdout, msg, strlen(msg));
            printf("\"}\n");
            if (rc)
                status = exit_for(rc);
        }
    } else if (!strcmp(cmd, "media-status")) {
        if (argc - i < 2) {
            fprintf(stderr, "rsl_driver: media-status NAME FILE\n");
            return 2;
        }
        size_t len;
        char *data = read_file(argv[i + 1], &len);
        if (!data) {
            fprintf(stderr, "rsl_driver: cannot read %s\n", argv[i + 1]);
            return 2;
        }
        int32_t state = -1;
        rc = rsl_media_status(ctx, argv[i], data, len, &state);
        free(data);
        if (rc)
            status = die_ctx(ctx, cmd, rc);
        else
            printf("{\"op\":\"media-status\",\"rc\":0,\"state\":%d}\n", state);
    } else if (!strcmp(cmd, "media-sha1")) {
        if (i >= argc) {
            fprintf(stderr, "rsl_driver: media-sha1 NAME\n");
            return 2;
        }
        uint8_t sha1[20];
        int32_t present = -1;
        rc = rsl_media_sha1(ctx, argv[i], sha1, &present);
        if (rc)
            status = die_ctx(ctx, cmd, rc);
        else {
            printf("{\"op\":\"media-sha1\",\"rc\":0,\"present\":%d,\"sha1\":\"", present);
            for (int k = 0; present == 1 && k < 20; k++)
                printf("%02x", sha1[k]);
            printf("\"}\n");
        }
    } else if (!strcmp(cmd, "media-registered")) {
        if (i >= argc) {
            fprintf(stderr, "rsl_driver: media-registered NAME\n");
            return 2;
        }
        int32_t reg = -1;
        rc = rsl_media_registered(ctx, argv[i], &reg);
        if (rc)
            status = die_ctx(ctx, cmd, rc);
        else
            printf("{\"op\":\"media-registered\",\"rc\":0,\"registered\":%d}\n", reg);
    } else if (!strcmp(cmd, "tls-probe")) {
        rsl_tls_probe_out o;
        rc = rsl_tls_probe(ctx, argv[i], (uint16_t)atol(argv[i + 1]), &o);
        char msg[512] = "";
        if (rc)
            rsl_last_error(ctx, msg, sizeof msg);
        printf("{\"op\":\"tls-probe\",\"rc\":%d,\"tls_version\":%d,\"not_before\":%lld,\"not_after\":%lld,"
               "\"now\":%lld,\"subject\":\"", rc, o.tls_version, (long long)o.not_before, (long long)o.not_after,
               (long long)o.now);
        json_str(stdout, o.subject, strlen(o.subject));
        printf("\",\"issuer\":\"");
        json_str(stdout, o.issuer, strlen(o.issuer));
        printf("\",\"error\":\"");
        json_str(stdout, msg, strlen(msg));
        printf("\"}\n");
        if (rc)
            status = exit_for(rc);
    } else if (!strcmp(cmd, "nested")) {
        struct note_walk w;
        memset(&w, 0, sizeof w);
        w.stop_after = -1;
        rsl_config c0 = {sizeof c0, 0, NULL, 0, 0, 0, NULL, NULL, 0};
        char e[256];
        w.nested_ctx = rsl_new(&c0, e, sizeof e);
        if (!w.nested_ctx) {
            fprintf(stderr, "rsl_driver: rsl_new: %s\n", e);
            return 1;
        }
        rc = rsl_notes_foreach(ctx, 0, on_note, &w);
        rsl_tls_probe_out o;
        int after = rsl_tls_probe(w.nested_ctx, "127.0.0.1", 1, &o);
        rsl_free(w.nested_ctx);
        printf("{\"op\":\"nested\",\"rc\":%d,\"inner_probe_rc\":%d,\"inner_new_null\":%d,\"after_probe_rc\":%d}\n", rc,
               w.nested_probe_rc, w.nested_new_null, after);
        /* inside: refused (RSL_E_STATE, no context made); after: the probe runs (port 1: refused) */
        status = (rc == RSL_E_CANCELLED && w.nested_probe_rc == RSL_E_STATE && w.nested_new_null && after == RSL_E_NETWORK)
                     ? 0
                     : 1;
    } else if (!strcmp(cmd, "roots")) {
        uint32_t count = 0;
        uint8_t sha[32];
        rc = rsl_builtin_roots(&count, sha);
        printf("{\"op\":\"roots\",\"rc\":%d,\"count\":%u,\"sha256\":\"", rc, count);
        for (int k = 0; rc == 0 && k < 32; k++)
            printf("%02x", sha[k]);
        printf("\"}\n");
        if (rc)
            status = exit_for(rc);
    } else if (!strcmp(cmd, "col-info")) {
        int64_t mod_ms = 0, usn = 0;
        rc = rsl_collection_info(ctx, &mod_ms, &usn);
        if (rc)
            status = die_ctx(ctx, cmd, rc);
        else
            printf("{\"op\":\"col-info\",\"rc\":0,\"mod\":%lld,\"usn\":%lld}\n", (long long)mod_ms, (long long)usn);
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
