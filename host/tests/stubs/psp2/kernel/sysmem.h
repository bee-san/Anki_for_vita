/* Host-only memory blocks (sdk.c counts them and refuses one when a test says). */
#ifndef AFV_TEST_SYSMEM_H
#define AFV_TEST_SYSMEM_H
#include <psp2/types.h>
#define SCE_KERNEL_MEMBLOCK_TYPE_USER_RW 0x0c20d060
SceUID sceKernelAllocMemBlock(const char *name, int type, SceSize size, void *opt);
int sceKernelGetMemBlockBase(SceUID uid, void **base);
int sceKernelFreeMemBlock(SceUID uid);
typedef struct SceKernelFreeMemorySizeInfo {
    int size;         /* sizeof(SceKernelFreeMemorySizeInfo) */
    int size_user;    /* free *_USER_RW */
    int size_cdram;   /* free USER_CDRAM_RW */
    int size_phycont; /* free USER_MAIN_PHYCONT_*_RW */
} SceKernelFreeMemorySizeInfo;
/* (the test's afv_test_sdk.free_user, .free_cdram, .free_phycont; free_rc < 0: it fails) */
int sceKernelGetFreeMemorySize(SceKernelFreeMemorySizeInfo *info);
#endif
