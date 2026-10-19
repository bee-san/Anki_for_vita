/* Host-only threads and mutexes: POSIX threads behind the SDK's calls (sdk.c), so a worker really runs
 * beside the frames the test draws. */
#ifndef AFV_TEST_THREADMGR_H
#define AFV_TEST_THREADMGR_H
#include <psp2/types.h>
#define SCE_KERNEL_THREAD_CPU_AFFINITY_MASK_DEFAULT 0
SceUID sceKernelCreateThread(const char *name, SceKernelThreadEntry entry, int priority, SceSize stack, SceUInt attr,
                             int cpu_affinity, const void *option);
int sceKernelStartThread(SceUID thid, SceSize args, void *argp);
int sceKernelWaitThreadEnd(SceUID thid, int *status, SceUInt *timeout);
int sceKernelDeleteThread(SceUID thid);
int sceKernelDelayThread(SceUInt delay_us);
SceUID sceKernelCreateMutex(const char *name, SceUInt attr, int count, void *option);
int sceKernelLockMutex(SceUID uid, int count, unsigned int *timeout);
int sceKernelUnlockMutex(SceUID uid, int count);
int sceKernelDeleteMutex(SceUID uid);
#endif
