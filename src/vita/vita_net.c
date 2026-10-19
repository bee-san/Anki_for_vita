/* The Vita's network for the engine (src/vita/vita_net.h). */
#include "vita_net.h"

#include <psp2/net/net.h>
#include <psp2/net/netctl.h>
#include <psp2/sysmodule.h>

#include "errors.h"

/* sceNetCtlInit when it was started already. vitasdk's psp2/net/netctl.h has no error codes; this
 * is the value VitaShell defines for it. */
#define AFV_NETCTL_ERROR_NOT_TERMINATED 0x80412102u

static unsigned char pool[AFV_VITA_NET_POOL] __attribute__((aligned(64)));
static int state; /* 0 not tried, 1 started, < 0 the first failure */

int afv_vita_net_start(void *ud)
{
    SceNetInitParam p;
    int rc;
    (void)ud;
    if (state)
        return state > 0 ? 0 : state;
    if (sceSysmoduleIsLoaded(SCE_SYSMODULE_NET) != SCE_SYSMODULE_LOADED &&
        sceSysmoduleLoadModule(SCE_SYSMODULE_NET) < 0)
        return state = AFV_E_NET;
    p.memory = pool;
    p.size = sizeof(pool);
    p.flags = 0;
    rc = sceNetInit(&p);
    if (rc < 0 && rc != (int)SCE_NET_ERROR_EBUSY) /* (EBUSY: started already, by the app) */
        return state = AFV_E_NET;
    rc = sceNetCtlInit();
    if (rc < 0 && rc != (int)AFV_NETCTL_ERROR_NOT_TERMINATED)
        return state = AFV_E_NET;
    state = 1;
    return 0;
}
