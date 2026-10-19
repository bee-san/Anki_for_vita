#include "shell_hold.h"

#include <psp2/kernel/processmgr.h>
#include <psp2/shellutil.h>

#include "applog.h"

#define KEYS (SCE_SHELL_UTIL_LOCK_TYPE_PS_BTN | SCE_SHELL_UTIL_LOCK_TYPE_POWEROFF_MENU)

void afv_shell_hold(int on, const char *who)
{
    static int initialised;
    int rc;
    if (on && !initialised) {
        sceShellUtilInitEvents(0);
        initialised = 1;
    }
    rc = on ? sceShellUtilLock(KEYS) : sceShellUtilUnlock(KEYS);
    if (rc < 0)
        afv_log("%s: the PS button and power-off menu %s refused (0x%08X)", who, on ? "lock" : "unlock", (unsigned)rc);
    if (on)
        afv_shell_keep_awake();
}

void afv_shell_keep_awake(void)
{
    sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DISABLE_AUTO_SUSPEND);
}
