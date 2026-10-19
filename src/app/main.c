/* Anki for Vita's entry on the Vita: the app (src/app/app.h) a frame a vblank, until the user leaves. A
 * normal application: it runs with a game's budget, and a game closes before it starts. */
#include <psp2/display.h>
#include <psp2/kernel/processmgr.h>
#include <string.h>
#include <vita2d.h>

#include "app.h"
#include "applog.h"
#include "paths.h"

/* newlib's heap, taken whole at the start: libvita2d's structures, the system font's library and the
 * keyboard's. The app's own code does not malloc, and the engine works in its own block (src/app/job.h).
 * [estimate: newlib's default heap would be larger; 16 MiB leaves an engine's small allocations room] */
#ifndef AFV_HEAP_BYTES
#define AFV_HEAP_BYTES (16 * 1024 * 1024)
#endif
int _newlib_heap_size_user = AFV_HEAP_BYTES;

static void engine_log(void *ud, const char *line)
{
    (void)ud;
    afv_log("engine: %s", line);
}

int main(void)
{
    AfvPlatform p;
    memset(&p, 0, sizeof(p));
    p.root = AFV_APP_ROOT;
    p.platform = "vita";
    p.log = engine_log;
    /* p.net and p.fs (SceNet and sceIo for the engine) come with the engine's Vita port; the engine of
     * this build (src/app/engine_none.c) needs neither. */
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
