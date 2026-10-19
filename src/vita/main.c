/* Anki for Vita's engine probe (ANKV00001): a headless app with no UI. It starts the engine on the
 * Vita's platform (root ux0:data/Anki_for_vita), reads the account and, when signed in, runs one
 * normal sync, writing what happens to ux0:data/Anki_for_vita/private/log.txt (the engine's log
 * callback), then exits. It links every engine component, so the eboot's sizes are the app's,
 * and it is where the UI helper starts from.
 *
 * Memory: the engine never mallocs. Its arena (afv_sync_arena_bytes: SQLite's heap, the TLS, HTTP
 * and zstd buffers, the working arena) is the static PROBE_ARENA_BYTES below, checked at run time;
 * SceNet's pool is net.c's 256 KiB; newlib's heap is kept small (4 MiB) because nothing uses it. */
#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "engine.h"
#include "errors.h"
#include "fs.h"
#include "net.h"

#define AFV_ROOT_DIR "ux0:data/Anki_for_vita"
#define LOG_PATH AFV_ROOT_DIR "/" AFV_PRIVATE "/log.txt"
/* At least afv_sync_arena_bytes(): 14,514,306 bytes in the Vita's build of this engine (7 MiB
 * SQLite heap, 6.5 MiB working arena, 256 KiB roots, the 33,178-byte TLS buffer, the 62,952-byte
 * AfvSync and 256 of alignment: sizes from arm-vita-eabi-gcc, 2026-10-19). main() refuses to
 * sync when the engine asks for more than this. */
#define PROBE_ARENA_BYTES ((size_t)15 * 1024 * 1024)

int _newlib_heap_size_user = 4 * 1024 * 1024;
/* The engine runs on the main thread: SceIoDirent (352 B) per listing level, 768 B paths and the
 * parsers' frames. 1 MiB is an estimate, not a measured stack peak. */
unsigned int sceUserMainThreadStackSize = 1024 * 1024;

static unsigned char arena_mem[PROBE_ARENA_BYTES] __attribute__((aligned(64)));

static void probe_log(void *ud, const char *line)
{
    SceUID fd = sceIoOpen(LOG_PATH, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0666);
    (void)ud;
    if (fd < 0)
        return;
    sceIoWrite(fd, line, strlen(line));
    sceIoWrite(fd, "\n", 1);
    sceIoClose(fd);
}

static void logf_(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void logf_(const char *fmt, ...)
{
    char line[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    probe_log(NULL, line);
}

static void on_progress(void *ud, int stage, uint64_t done, uint64_t total)
{
    int *last = (int *)ud;
    if (stage != *last) { /* one line per stage, not per byte */
        *last = stage;
        logf_("probe: stage %d (%llu/%llu)", stage, (unsigned long long)done, (unsigned long long)total);
    }
}

static int on_stopped(void *ud)
{
    (void)ud;
    return afv_vita_net_cancelled();
}

int main(void)
{
    static AfvNet net;
    static AfvSyncFs fs;
    AfvPlatform p;
    AfvSyncAccount acc;
    AfvSyncResult r;
    AfvSyncUi ui;
    AfvArena a;
    int rc, last_stage = -1;

    afv_vita_net_init(&net);
    afv_vita_fs(&fs);
    memset(&p, 0, sizeof(p));
    p.root = AFV_ROOT_DIR;
    p.platform = "vita";
    p.net = &net;
    p.fs = &fs;
    p.log = probe_log;
    p.allow_http = 0; /* never on the Vita (src/core/sync.c refuses AFV_SYNC_ALLOW_HTTP there) */
    if ((rc = afv_engine_start(&p))) {
        logf_("probe: afv_engine_start: %d", rc); /* (log.txt may be unwritable too) */
        afv_vita_net_term();
        return 1;
    }
    logf_("probe: %s %s started", AFV_APP_NAME, AFV_APP_VERSION);
    if ((rc = afv_sync_account_load(&acc))) {
        logf_("probe: account: %d", rc);
        return 1;
    }
    if (!acc.signed_in) {
        logf_("probe: signed out: nothing to sync");
        return 0;
    }
    if (afv_sync_arena_bytes() > sizeof(arena_mem)) {
        logf_("probe: the arena is %u bytes, the engine needs %u", (unsigned)sizeof(arena_mem),
              (unsigned)afv_sync_arena_bytes());
        return 1;
    }
    afv_arena_init(&a, arena_mem, sizeof(arena_mem));
    memset(&ui, 0, sizeof(ui));
    ui.ud = &last_stage;
    ui.progress = on_progress;
    ui.stopped = on_stopped;
    afv_vita_net_clear();
    memset(&r, 0, sizeof(r));
    rc = afv_sync_run(&a, AFV_SYNC_NORMAL, &ui, &r);
    {
        AfvSyncStats st;
        afv_sync_stats(&st);
        logf_("probe: sync rc=%d outcome=%d notes=%lld added=%d media_up=%d media_down=%d: %s", rc, r.outcome,
              (long long)r.notes, r.notes_added, r.media_up, r.media_down, r.message);
        logf_("probe: peaks: sqlite %lld, work %u, zstd %u of %u; sent %llu, received %llu, %d requests",
              (long long)st.sqlite_heap_peak, (unsigned)st.work_arena_peak, (unsigned)st.zstd_workspace_peak,
              (unsigned)st.arena_total, (unsigned long long)st.sent_bytes, (unsigned long long)st.recv_bytes,
              st.requests);
    }
    afv_vita_net_term();
    return rc ? 1 : 0;
}
