/* Host-only SDK types for the app's host tests (host/tests/stubs/sdk.c implements the calls). The
 * Vita build never includes these headers. */
#ifndef AFV_TEST_PSP2_TYPES_H
#define AFV_TEST_PSP2_TYPES_H
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
typedef int SceUID;
typedef unsigned int SceSize;
typedef unsigned int SceUInt;
typedef unsigned int SceUInt32;
typedef int SceSSize;
typedef int64_t SceOff;
typedef int (*SceKernelThreadEntry)(SceSize args, void *argp);
#endif
