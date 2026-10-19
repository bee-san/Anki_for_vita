/* Host-only process calls: the test's clock, the auto-suspend tick (counted), the exit. */
#ifndef AFV_TEST_PROCESSMGR_H
#define AFV_TEST_PROCESSMGR_H
#include <psp2/types.h>
#define SCE_KERNEL_POWER_TICK_DISABLE_AUTO_SUSPEND 1
uint64_t sceKernelGetProcessTimeWide(void);
int sceKernelPowerTick(int type);
int sceKernelExitProcess(int status);
#endif
