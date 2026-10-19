/* Host-only memory blocks (sdk.c counts them and refuses one when a test says). */
#ifndef AFV_TEST_SYSMEM_H
#define AFV_TEST_SYSMEM_H
#include <psp2/types.h>
#define SCE_KERNEL_MEMBLOCK_TYPE_USER_RW 0x0c20d060
SceUID sceKernelAllocMemBlock(const char *name, int type, SceSize size, void *opt);
int sceKernelGetMemBlockBase(SceUID uid, void **base);
int sceKernelFreeMemBlock(SceUID uid);
#endif
