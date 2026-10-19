/* vita_main.c: rsl_driver as a Vita program (engine/rslib/build.sh vita-link): the bridge's
 * staticlib, the C driver and newlib linked with arm-vita-eabi-gcc, then vita-elf-create and
 * vita-make-fself as a normal application, as Anki for Vita is (title ANKV00001: the game budget,
 * CPU0-2; a game is closed while it runs).
 *
 * It exists to measure the real linked sizes and imports; it has not run on a console (hardware is
 * paused). On a console it would read its arguments from ux0:data/Anki_for_vita/private/driver/args.txt
 * (one per line, as rsl_driver's command line), start the network (SceNet, SceNetCtl: newlib's sockets
 * need sceNetInit first), run one command and append its output to .../driver/out.txt. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <psp2/kernel/processmgr.h>
#include <psp2/net/net.h>
#include <psp2/net/netctl.h>
#include <psp2/sysmodule.h>

int run_driver(int argc, char **argv);

/* The engine's heap: the host-measured peak of a sync is under 8 MiB with the bridge's SQLite
 * limits (see the report); the app's own heap budget is its choice. */
int _newlib_heap_size_user = 64 * 1024 * 1024;

#define NET_POOL (256 * 1024)
#define DIR_ "ux0:data/Anki_for_vita/private/driver/"

static int net_start(void)
{
    if (sceSysmoduleLoadModule(SCE_SYSMODULE_NET) < 0)
        return -1;
    SceNetInitParam p;
    p.memory = malloc(NET_POOL);
    p.size = NET_POOL;
    p.flags = 0;
    if (!p.memory || sceNetInit(&p) < 0)
        return -1;
    return sceNetCtlInit() < 0 ? -1 : 0;
}

int main(void)
{
    static char buf[4096];
    char *argv[64];
    int argc = 0;
    argv[argc++] = "rsl_driver";
    FILE *f = fopen(DIR_ "args.txt", "r");
    if (f) {
        size_t n = fread(buf, 1, sizeof buf - 1, f);
        fclose(f);
        buf[n] = 0;
        for (char *line = strtok(buf, "\n"); line && argc < 63; line = strtok(NULL, "\n"))
            if (*line)
                argv[argc++] = line;
    } else {
        argv[argc++] = "--col";
        argv[argc++] = DIR_ "collection.anki2";
        argv[argc++] = "counts";
    }
    argv[argc] = NULL;
    freopen(DIR_ "out.txt", "a", stdout);
    freopen(DIR_ "out.txt", "a", stderr);
    int rc = net_start() == 0 ? run_driver(argc, argv) : 90;
    fflush(stdout);
    sceKernelExitProcess(rc);
    return rc;
}
