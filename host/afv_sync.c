/* afv-sync: Anki for Vita's engine on the host (docs/engine.md), for the integration tests
 * (host/tests/test_sync.py) and the measurements. ROOT plays the Vita's ux0:data/Anki_for_vita:
 * interface.json, status.json, inbox/, outbox/ and private/ (account.json, collection.anki2,
 * media/, media.db, log.txt, extra_roots.pem).
 *
 *   afv-sync --root ROOT sign-in --server URL --user USER   (the password from $ANKI_SYNC_PASS)
 *   afv-sync --root ROOT sync [--download | --upload] [--media-download]
 *   afv-sync --root ROOT sign-out | account | dump-counts
 *
 * Options: --fail-send N / --fail-recv N (each connection fails after N bytes), --clock-offset S,
 * --stop-after-requests N (the ui's stop, after N requests), --measure (the peaks as JSON).
 * Exit status: 0 done, 3 a full sync is required, 1 an error (its code and sentence on stderr). */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <time.h>

#include "col.h"
#include "engine.h"
#include "errors.h"
#include "fs_posix.h"
#include "net_posix.h"
#include "sqlite3.h"

static unsigned char arena_mem[16u * 1024u * 1024u] __attribute__((aligned(64)));
static FILE *log_file;
static int stop_after = -1;
static AfvSyncFs fs;
static AfvPosixNet pn;

static void tool_log(void *ud, const char *line)
{
    (void)ud;
    fprintf(stderr, "%s\n", line);
    if (log_file) {
        fprintf(log_file, "%s\n", line);
        fflush(log_file);
    }
}

static int progress_stage = -1;

static void tool_progress(void *ud, int stage, uint64_t done, uint64_t total)
{
    (void)ud, (void)done, (void)total;
    progress_stage = stage;
}

/* --stop-after-requests N: the stop arrives at the engine's N-th check (one before each request
 * and in each long loop): a cancel at a known step, for the tests. */
static int checks;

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

static long peak_rss_kb(void)
{
    struct rusage ru;
    getrusage(RUSAGE_SELF, &ru);
    return ru.ru_maxrss;
}

static int dump_counts(const char *root)
{
    static unsigned char heap[4u * 1024u * 1024u] __attribute__((aligned(64)));
    static unsigned char work[1u * 1024u * 1024u] __attribute__((aligned(64)));
    char path[600];
    AfvCol col;
    AfvColCounts k;
    AfvColMeta m;
    AfvArena a;
    int rc;
    afv_arena_init(&a, work, sizeof(work));
    sqlite3_shutdown();
    if ((rc = afv_col_global_init(heap, sizeof(heap))))
        return rc;
    snprintf(path, sizeof(path), "%s/%s", root, AFV_COLLECTION);
    if ((rc = afv_col_open(&col, path)))
        return rc;
    rc = afv_col_counts(&col, &a, &k);
    if (rc == AFV_E_SYNC_STATE) /* (pending rows are fine here) */
        rc = 0;
    if (!rc)
        rc = afv_col_meta(&col, &m);
    if (!rc)
        printf("{\"cards\":%lld,\"notes\":%lld,\"revlog\":%lld,\"graves\":%lld,\"notetypes\":%lld,\"decks\":%lld,"
               "\"deck_config\":%lld,\"mod\":%lld,\"scm\":%lld,\"usn\":%lld,\"ls\":%lld}\n",
               (long long)k.cards, (long long)k.notes, (long long)k.revlog, (long long)k.graves,
               (long long)k.notetypes, (long long)k.decks, (long long)k.deck_config, (long long)m.mod,
               (long long)m.scm, (long long)m.usn, (long long)m.ls);
    afv_col_close(&col);
    sqlite3_shutdown();
    return rc;
}

int main(int argc, char **argv)
{
    AfvNet net;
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
                !strcmp(argv[i], "--fail-send") || !strcmp(argv[i], "--fail-recv") ||
                !strcmp(argv[i], "--clock-offset") || !strcmp(argv[i], "--stop-after-requests"))
                i++;
            continue;
        }
        if (!cmd)
            cmd = argv[i];
    }
    if (!root || !cmd) {
        fprintf(stderr, "usage: afv-sync --root ROOT sign-in|sync|sign-out|account|dump-counts [options]\n");
        return 2;
    }
    mkdir(root, 0755);
    snprintf(log_path, sizeof(log_path), "%s/private", root);
    mkdir(log_path, 0755);
    snprintf(log_path, sizeof(log_path), "%s/private/log.txt", root);
    log_file = fopen(log_path, "a");
    if (!strcmp(cmd, "dump-counts"))
        return dump_counts(root) ? 1 : 0;

    afv_net_posix_init(&pn, &net);
    if ((v = arg_value(argc, argv, "--fail-send")))
        pn.fail_after = atoll(v);
    if ((v = arg_value(argc, argv, "--fail-recv")))
        pn.fail_recv_after = atoll(v);
    if ((v = arg_value(argc, argv, "--clock-offset")))
        pn.clock_offset = atoll(v);
    if ((v = arg_value(argc, argv, "--stop-after-requests")))
        stop_after = atoi(v);
    afv_fs_posix(&fs);
    memset(&p, 0, sizeof(p));
    p.root = root;
    p.platform = "host";
    p.net = &net;
    p.fs = &fs;
    p.log = tool_log;
#ifdef AFV_SYNC_ALLOW_HTTP
    p.allow_http = 1;
#endif
    p.media_download = has_arg(argc, argv, "--media-download");
    if (afv_engine_start(&p)) {
        fprintf(stderr, "afv-sync: cannot write %s/interface.json\n", root);
        return 1;
    }
    afv_arena_init(&a, arena_mem, sizeof(arena_mem));
    if (!strcmp(cmd, "sign-in")) {
        const char *server = arg_value(argc, argv, "--server"), *user = arg_value(argc, argv, "--user");
        char *pass = getenv("ANKI_SYNC_PASS"), msg[256];
        if (!server || !user || !pass) {
            fprintf(stderr, "afv-sync: sign-in needs --server, --user and $ANKI_SYNC_PASS\n");
            return 2;
        }
        rc = afv_sync_sign_in(&a, server, user, pass, &ui, msg, sizeof(msg));
        printf("{\"rc\":%d,\"message\":\"%s\"}\n", rc, msg);
    } else if (!strcmp(cmd, "sign-out")) {
        rc = afv_sync_sign_out();
        printf("{\"rc\":%d}\n", rc);
    } else if (!strcmp(cmd, "account")) {
        AfvSyncAccount acc;
        rc = afv_sync_account_load(&acc);
        printf("{\"rc\":%d,\"signed_in\":%d,\"endpoint\":\"%s\",\"last_sync\":%lld}\n", rc, acc.signed_in, acc.endpoint,
               (long long)acc.last_sync);
    } else if (!strcmp(cmd, "sync")) {
        AfvSyncResult r;
        int mode = has_arg(argc, argv, "--download") ? AFV_SYNC_FULL_DOWNLOAD
                   : has_arg(argc, argv, "--upload") ? AFV_SYNC_FULL_UPLOAD : AFV_SYNC_NORMAL;
        rc = afv_sync_run(&a, mode, &ui, &r);
        printf("{\"rc\":%d,\"outcome\":%d,\"upload_ok\":%d,\"download_ok\":%d,\"added\":%d,\"present\":%d,"
               "\"duplicate\":%d,\"rejected\":%d,\"done\":%d,\"media_up\":%d,\"media_down\":%d,\"media_recorded\":%d,"
               "\"notes\":%lld,\"message\":\"%s\"}\n",
               r.rc, r.outcome, r.upload_ok, r.download_ok, r.notes_added, r.notes_present, r.notes_duplicate,
               r.notes_rejected, r.notes_done, r.media_up, r.media_down, r.media_recorded, (long long)r.notes,
               r.message);
        if (!rc && r.outcome == AFV_SYNC_FULL_REQUIRED)
            rc = 3;
        else if (rc)
            fprintf(stderr, "afv-sync: sync: rc=%d: %s\n", rc, r.message);
    } else {
        fprintf(stderr, "afv-sync: unknown command %s\n", cmd);
        return 2;
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    if (has_arg(argc, argv, "--measure")) {
        AfvSyncStats st;
        afv_sync_stats(&st);
        printf("{\"measure\":{\"command\":\"%s\",\"rc\":%d,\"seconds\":%.3f,\"sqlite_heap_peak\":%lld,"
               "\"work_arena_peak\":%zu,\"zstd_workspace_peak\":%zu,\"arena_total\":%zu,\"sent_bytes\":%llu,"
               "\"recv_bytes\":%llu,\"requests\":%d,\"peak_rss_kb\":%ld}}\n",
               cmd, rc, (double)(t1.tv_sec - t0.tv_sec) + (double)(t1.tv_nsec - t0.tv_nsec) / 1e9,
               (long long)st.sqlite_heap_peak, st.work_arena_peak, st.zstd_workspace_peak, st.arena_total,
               (unsigned long long)st.sent_bytes, (unsigned long long)st.recv_bytes, st.requests, peak_rss_kb());
    }
    if (log_file)
        fclose(log_file);
    return rc == 3 ? 3 : rc ? 1 : 0;
}
