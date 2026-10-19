#include "net.h"

#include <psp2/net/net.h>
#include <psp2/net/netctl.h>
#include <psp2/sysmodule.h>

static unsigned char pool[AFV_VITA_NET_POOL] __attribute__((aligned(64)));
static int started;

int afv_vita_net_start(void *ud)
{
    SceNetInitParam p;
    int rc;
    (void)ud;
    if (started)
        return 0;
    if ((rc = sceSysmoduleLoadModule(SCE_SYSMODULE_NET)) < 0)
        return rc;
    p.memory = pool;
    p.size = sizeof(pool);
    p.flags = 0;
    if ((rc = sceNetInit(&p)) < 0)
        return rc;
    if ((rc = sceNetCtlInit()) < 0)
        return rc;
    started = 1;
    return 0;
}
