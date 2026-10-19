/* Anki for Vita's entry on the Vita: the app (src/app/app.h) a frame a vblank, until the user leaves. A
 * normal application: it runs with a game's budget, and a game closes before it starts. */
#include <psp2/display.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/rtc.h>
#include <string.h>
#include <vita2d.h>

#include "app.h"
#include "applog.h"
#include "fs.h"
#include "paths.h"
#include "../vita/vita_fs.h" /* afv_vita_fs: feat/engine's sceIo files */
#if AFV_WITH_NET
#include "../vita/vita_net.h" /* afv_vita_net_start: SceNet for the engine (feat/engine) */
#endif

/* newlib's heap, taken whole at the start: libvita2d's structures, the system font's library and the
 * keyboard's, the extra-roots reader's 160 KiB (src/app/app.c read_roots, roots_trust: taken for each call
 * and freed), and with the engine the bridge's own heap (48 MiB then: vita/CMakeLists.txt). The engine's
 * C layer works in its own block (src/app/job.h). [estimate: 16 MiB leaves the build with no engine room] */
#ifndef AFV_HEAP_BYTES
#define AFV_HEAP_BYTES (16 * 1024 * 1024)
#endif
int _newlib_heap_size_user = AFV_HEAP_BYTES;

static void engine_log(void *ud, const char *line)
{
    (void)ud;
    afv_log("engine: %s", line);
}

/* Seconds UTC from the Vita's clock, <= 0 when it cannot be read. */
static int64_t unix_time(void *ud)
{
    SceRtcTick tick;
    (void)ud;
    if (sceRtcGetCurrentTick(&tick) < 0 || tick.tick <= 62135596800000000ull)
        return 0;
    return (int64_t)((tick.tick - 62135596800000000ull) / 1000000u);
}

int main(void)
{
    static AfvFs fs;
    AfvPlatform p;
    memset(&p, 0, sizeof(p));
    afv_vita_fs(&fs); /* src/vita/vita_fs.c: the engine's files over sceIo */
    p.root = AFV_APP_ROOT;
    p.fs = &fs;
    p.log = engine_log;
    p.unix_time = unix_time;
#if AFV_WITH_NET
    p.net_start = afv_vita_net_start; /* SceNet before the engine's first network call */
#endif
    /* (a build with no engine, src/app/engine_none.c, has no network code at all) */
    if (afv_app_init(&p) < 0) {
        sceKernelExitProcess(1);
        return 1;
    }
    while (!afv_app_frame())
        sceDisplayWaitVblankStart();
    afv_app_quit();
    vita2d_fini();
    sceKernelExitProcess(0);
    return 0;
}
