/* Host-only SceShellUtil: the PS button and power-off menu lock (sdk.c records it). */
#ifndef AFV_TEST_SHELLUTIL_H
#define AFV_TEST_SHELLUTIL_H
#include <psp2/types.h>
#define SCE_SHELL_UTIL_LOCK_TYPE_PS_BTN 0x1
#define SCE_SHELL_UTIL_LOCK_TYPE_POWEROFF_MENU 0x4
int sceShellUtilInitEvents(int unk);
int sceShellUtilLock(int type);
int sceShellUtilUnlock(int type);
#endif
