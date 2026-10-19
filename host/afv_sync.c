/* afv-sync: Anki for Vita's engine (src/core/engine.h) on the host, for the integration tests
 * (tests/engine/test_engine.py) and the measurements. ROOT plays the Vita's ux0:data/Anki_for_vita:
 * interface.json, status.json, inbox/, outbox/, index/ and private/ (account.json, collection.anki2,
 * collection.media/, log.txt, extra_roots.pem).
 *
 *   afv-sync --root ROOT sign-in --server URL --user USER [--trust-roots SHA256]
 *                                          (the password from $ANKI_SYNC_PASS; SHA256: the extra
 *                                          roots file's, as `roots` shows it, trusted for this host)
 *   afv-sync --root ROOT roots              what private/extra_roots.pem holds (the Account screen's)
 *   afv-sync --root ROOT trust SHA256|off   the signed-in account's extra-roots pin
 *   afv-sync --root ROOT sync [--download | --upload]
 *   afv-sync --root ROOT sign-out | account
 *
 * --stop-after N: the ui's stop at the engine's N-th check (a cancel at a known point);
 * --measure: the run's figures as JSON. Exit: 0 done, 3 a full sync is required, 1 an error. */
#define _GNU_SOURCE /* (RTLD_DEFAULT for dlsym) */
#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <time.h>

#include "engine.h"
#include "errors.h"
#include "fs_posix.h"

static unsigned char arena_mem[16u * 1024u * 1024u] __attribute__((aligned(64)));
static unsigned char hammer_mem[256u * 1024u] __attribute__((aligned(64)));

/* --hammer (audit F1's scenario): while the sync runs, another thread does what the app's pages do,
 * reading the account and the extra-roots file; and the sync's progress calls try a sign-out and a
 * trust change, which must be refused (busy) while the sync runs. */
static int hammer_on;
static volatile int hammer_stop;
static long hammer_loads, hammer_load_errors, hammer_busy, hammer_not_busy;

static void *hammer(void *arg)
{
    AfvArena a;
    (void)arg;
    afv_arena_init(&a, hammer_mem, sizeof(hammer_mem));
    while (!hammer_stop) {
        AfvSyncAccount acc;
        AfvExtraRoots er;
        int rc = afv_sync_account_load(&acc);
        hammer_loads++;
        if (rc || !acc.signed_in || afv_sync_extra_roots_info(&a, &er))
            hammer_load_errors++;
    }
    return NULL;
}
static FILE *log_file;
static int stop_after = -1, checks;

static void tool_log(void *ud, const char *line)
{
    (void)ud;
    fprintf(stderr, "%s\n", line);
    if (log_file) {
        fprintf(log_file, "%s\n", line);
        fflush(log_file);
    }
}

/* --no-net: the network never starts (a test can then show that a refusal comes before it) */
static int no_net(void *ud)
{
    (void)ud;
    return -1;
}

static int64_t tool_time(void *ud)
{
    (void)ud;
    return (int64_t)time(NULL);
}

static int progress_log;

static void tool_progress(void *ud, int stage, uint64_t done, uint64_t total)
{
    (void)ud;
    if (progress_log)
        fprintf(stderr, "progress %d %llu %llu\n", stage, (unsigned long long)done, (unsigned long long)total);
    if (hammer_on) { /* (inside the sync: both must be refused) */
        if (afv_sync_sign_out() == AFV_E_BUSY)
            hammer_busy++;
        else
            hammer_not_busy++;
        if (afv_sync_trust(NULL, NULL) == AFV_E_BUSY)
            hammer_busy++;
        else
            hammer_not_busy++;
    }
}

static int tool_stopped(void *ud)
{
    (void)ud;
    return stop_after >= 0 && ++checks > stop_after;
}

static const char *arg_value(int argc, char **argv, const char *name)
{
    for (int i = 0; i < argc - 1; i++)
        if (!strcmp(argv[i], name))
            return argv[i + 1];
    return NULL;
}

static int has_arg(int argc, char **argv, const char *name)
{
    for (int i = 0; i < argc; i++)
        if (!strcmp(argv[i], name))
            return 1;
    return 0;
}

/* A string as a JSON string (the results' messages are the engine's own sentences). */
static void json_out(const char *s)
{
    putchar('"');
    for (; *s; s++) {
        if (*s == '"' || *s == '\\')
            printf("\\%c", *s);
        else if ((unsigned char)*s < 0x20)
            printf("\\u%04x", (unsigned char)*s);
        else
            putchar(*s);
    }
    putchar('"');
}

int main(int argc, char **argv)
{
    AfvFs fs;
    AfvPlatform p;
    AfvArena a;
    AfvSyncUi ui = {NULL, tool_progress, tool_stopped};
    const char *root = arg_value(argc, argv, "--root"), *cmd = NULL, *v;
    char log_path[600];
    struct timespec t0, t1;
    int rc = 0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (int i = 1; i < argc; i++) {
        if (argv[i][0] == '-') {
            if (!strcmp(argv[i], "--root") || !strcmp(argv[i], "--server") || !strcmp(argv[i], "--user") ||
                !strcmp(argv[i], "--stop-after") || !strcmp(argv[i], "--trust-roots") || !strcmp(argv[i], "--tls-host"))
                i++;
            continue;
        }
        if (!cmd)
            cmd = argv[i];
    }
    if (!root || !cmd) {
        fprintf(stderr, "usage: afv-sync --root ROOT sign-in|sync|sign-out|account [options]\n");
        return 2;
    }
    if ((v = arg_value(argc, argv, "--stop-after")))
        stop_after = atoi(v);
    mkdir(root, 0755);
    snprintf(log_path, sizeof(log_path), "%s/private", root);
    mkdir(log_path, 0755);
    snprintf(log_path, sizeof(log_path), "%s/private/log.txt", root);
    log_file = fopen(log_path, "a");
    afv_fs_posix(&fs);
    memset(&p, 0, sizeof(p));
    p.root = root;
    p.fs = &fs;
    p.log = tool_log;
    p.unix_time = tool_time;
    if (has_arg(argc, argv, "--no-net"))
        p.net_start = no_net;
    progress_log = has_arg(argc, argv, "--progress-log");
    if ((rc = afv_engine_start(&p))) {
        fprintf(stderr, "afv-sync: cannot write %s/interface.json (%d)\n", root, rc);
        return 1;
    }
    afv_arena_init(&a, arena_mem, sizeof(arena_mem));
    if (!strcmp(cmd, "sign-in")) {
        const char *server = arg_value(argc, argv, "--server"), *user = arg_value(argc, argv, "--user");
        char *pass = getenv("ANKI_SYNC_PASS"), msg[AFV_MESSAGE_MAX];
        if (!server || !user || !pass) {
            fprintf(stderr, "afv-sync: sign-in needs --server, --user and $ANKI_SYNC_PASS\n");
            return 2;
        }
        rc = afv_sync_sign_in_trusting(&a, server, user, pass, arg_value(argc, argv, "--trust-roots"), &ui, msg, sizeof(msg));
        printf("{\"rc\":%d,\"message\":", rc);
        json_out(msg);
        printf("}\n");
    } else if (!strcmp(cmd, "sign-out")) {
        rc = afv_sync_sign_out();
        printf("{\"rc\":%d}\n", rc);
    } else if (!strcmp(cmd, "account")) {
        AfvSyncAccount acc;
        rc = afv_sync_account_load(&acc);
        printf("{\"rc\":%d,\"signed_in\":%d,\"extra_roots\":%d,\"extra_roots_changed\":%d,\"last_sync\":%lld}\n", rc,
               acc.signed_in, acc.extra_roots, acc.extra_roots_changed, (long long)acc.last_sync);
    } else if (!strcmp(cmd, "self-test")) {
        static const char *const steps[] = {"tls", "roots", "collection", "inbox", "index"};
        const char *which = NULL;
        char line[400];
        int step = -1;
        for (int i = 1; i < argc; i++)
            if (!strcmp(argv[i], "self-test") && i + 1 < argc)
                which = argv[i + 1];
        for (int i = 0; which && i < AFV_SELF_STEPS; i++)
            if (!strcmp(which, steps[i]))
                step = i;
        if (step < 0) {
            fprintf(stderr, "afv-sync: self-test tls|roots|collection|inbox|index\n");
            return 2;
        }
        rc = afv_sync_self_test(&a, step, arg_value(argc, argv, "--tls-host"), &ui, line, sizeof(line));
        printf("{\"rc\":%d,\"line\":", rc);
        json_out(line);
        printf("}\n");
    } else if (!strcmp(cmd, "roots")) {
        AfvExtraRoots er;
        rc = afv_sync_extra_roots_info(&a, &er);
        printf("{\"rc\":%d,\"present\":%d,\"certs\":%d,\"subject\":", rc, er.present, er.certs);
        json_out(er.subject);
        printf(",\"fingerprint\":\"%s\",\"file_sha256\":\"%s\"}\n", er.fingerprint, er.file_sha256);
    } else if (!strcmp(cmd, "trust")) {
        const char *sha = NULL;
        for (int i = 1; i < argc; i++)
            if (!strcmp(argv[i], "trust") && i + 1 < argc)
                sha = argv[i + 1];
        rc = !sha ? 2 : afv_sync_trust(&a, strcmp(sha, "off") ? sha : NULL);
        printf("{\"rc\":%d}\n", rc);
    } else if (!strcmp(cmd, "sync")) {
        AfvSyncResult r;
        int mode = has_arg(argc, argv, "--download") ? AFV_SYNC_FULL_DOWNLOAD
                   : has_arg(argc, argv, "--upload") ? AFV_SYNC_FULL_UPLOAD : AFV_SYNC_NORMAL;
        pthread_t th;
        int hammering = has_arg(argc, argv, "--hammer") && !pthread_create(&th, NULL, hammer, NULL);
        hammer_on = hammering;
        rc = afv_sync_run(&a, mode, &ui, &r);
        hammer_on = 0;
        if (hammering) {
            hammer_stop = 1;
            pthread_join(th, NULL);
            fprintf(stderr, "hammer: %ld account loads, %ld failed; sign-out refused busy %ld times, not refused %ld\n",
                    hammer_loads, hammer_load_errors, hammer_busy, hammer_not_busy);
        }
        printf("{\"rc\":%d,\"outcome\":%d,\"upload_ok\":%d,\"download_ok\":%d,\"added\":%d,\"present\":%d,"
               "\"duplicate\":%d,\"rejected\":%d,\"done\":%d,\"pending\":%d,\"notes\":%lld,\"message\":",
               r.rc, r.outcome, r.upload_ok, r.download_ok, r.notes_added, r.notes_present, r.notes_duplicate,
               r.notes_rejected, r.notes_done, r.notes_pending, (long long)r.notes);
        json_out(r.message);
        printf("}\n");
        if (hammering)
            printf("{\"hammer\":{\"loads\":%ld,\"load_errors\":%ld,\"busy\":%ld,\"not_busy\":%ld}}\n", hammer_loads,
                   hammer_load_errors, hammer_busy, hammer_not_busy);
        if (!rc && r.outcome == AFV_SYNC_FULL_REQUIRED)
            rc = 3;
    } else {
        fprintf(stderr, "afv-sync: unknown command %s\n", cmd);
        return 2;
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    if (has_arg(argc, argv, "--measure")) {
        AfvSyncStats st;
        struct rusage ru;
        void (*hc)(uint64_t *, uint64_t *) = (void (*)(uint64_t *, uint64_t *))dlsym(RTLD_DEFAULT, "heapcount_stats");
        uint64_t hc_now = 0, hc_peak = 0;
        afv_sync_stats(&st);
        getrusage(RUSAGE_SELF, &ru);
        if (hc) /* (engine/rslib/driver/heapcount.so preloaded: every malloc'd byte, the bridge's and libc's) */
            hc(&hc_now, &hc_peak);
        printf("{\"measure\":{\"command\":\"%s\",\"rc\":%d,\"seconds\":%.3f,\"arena_peak\":%zu,\"arena_total\":%zu,"
               "\"bridge_heap_peak\":%llu,\"sqlite_heap_peak\":%lld,\"malloc_peak\":%llu,\"peak_rss_kb\":%ld}}\n",
               cmd, rc, (double)(t1.tv_sec - t0.tv_sec) + (double)(t1.tv_nsec - t0.tv_nsec) / 1e9, st.arena_peak,
               st.arena_total, (unsigned long long)st.bridge_heap_peak, (long long)st.sqlite_heap_peak,
               (unsigned long long)hc_peak, ru.ru_maxrss);
    }
    if (log_file)
        fclose(log_file);
    return rc == 3 ? 3 : rc ? 1 : 0;
}
