/* engine_smoke: the engine's C layer and the rslib bridge linked into one Vita SELF (a normal
 * application), for CI's engine-vita job: that it all compiles and links for the Vita, its sizes, and
 * that it imports no network library but SceNet and SceNetCtl. Run on a console, it starts the
 * engine on ux0:data/Anki_for_vita, reads the account and, only when private/smoke-sync exists, syncs
 * once; it writes what it did to private/smoke.txt. It is not the app (feat/app-ui is). */
#include <psp2/kernel/processmgr.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "engine.h"
#include "vita_fs.h"
#include "vita_net.h"

/* newlib's heap: the bridge's (about 8 MiB at 50k notes, AFV_BRIDGE_HEAP_ESTIMATE) and room to spare
 * [estimate; the app's own figure is feat/app-ui's]. */
int _newlib_heap_size_user = 32 * 1024 * 1024;

static unsigned char arena_mem[12u * 1024u * 1024u] __attribute__((aligned(64)));
static FILE *out;

static void smoke_log(void *ud, const char *line)
{
    (void)ud;
    if (out)
        fprintf(out, "%s\n", line);
}

static int64_t smoke_time(void *ud)
{
    (void)ud;
    return (int64_t)time(NULL);
}

int main(void)
{
    AfvFs fs;
    AfvPlatform p;
    AfvArena a;
    AfvSyncAccount acc;
    FILE *flag;
    afv_vita_fs(&fs);
    memset(&p, 0, sizeof(p));
    p.root = "ux0:data/Anki_for_vita";
    p.fs = &fs;
    p.log = smoke_log;
    p.unix_time = smoke_time;
    p.net_start = afv_vita_net_start;
    fs.mkdir(fs.ud, "ux0:data/Anki_for_vita");
    fs.mkdir(fs.ud, "ux0:data/Anki_for_vita/private");
    out = fopen("ux0:data/Anki_for_vita/private/smoke.txt", "w");
    smoke_log(NULL, afv_engine_start(&p) ? "engine: did not start" : "engine: started");
    afv_sync_account_load(&acc);
    smoke_log(NULL, acc.signed_in ? "account: signed in" : "account: not signed in");
    if ((flag = fopen("ux0:data/Anki_for_vita/private/smoke-sync", "r")) != NULL) {
        AfvSyncResult r;
        fclose(flag);
        afv_arena_init(&a, arena_mem, sizeof(arena_mem));
        afv_sync_run(&a, AFV_SYNC_NORMAL, NULL, &r);
        smoke_log(NULL, r.message);
    }
    if (out)
        fclose(out);
    sceKernelExitProcess(0);
    return 0;
}
