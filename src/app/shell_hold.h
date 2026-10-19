/* The PS button and the power-off menu held, and auto-suspend kept off, while the app does something
 * that must not be left half done by a suspend or by the app being closed: a sign-in or a sync. The
 * calls are Rubi_for_vita's Install page's (settings/install.c lock(), as VitaShell holds them for its
 * installs; third_party/README.md): the system's
 * own keys cannot leave the app, and the console does not suspend by itself, until it is released. */
#ifndef AFV_SHELL_HOLD_H
#define AFV_SHELL_HOLD_H

/* on 1: held (sceShellUtilLock of the PS button and the power-off menu, and an auto-suspend tick);
 * 0: released. A refusal is logged with who ("sync: the PS button and power-off menu lock refused"),
 * and the work goes on, as the install's does. */
void afv_shell_hold(int on, const char *who);
/* Auto-suspend kept off a while longer (sceKernelPowerTick): every AFV_SHELL_TICK_US while held. */
void afv_shell_keep_awake(void);
#define AFV_SHELL_TICK_US 10000000u /* VitaShell's 10 s (utils.c), the install's */

#endif
