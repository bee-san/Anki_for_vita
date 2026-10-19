/* Host-only SceIo boundary: the app's paths ("ux0:data/...") are files under the test's directory
 * (host/tests/stubs/sdk_io.c, with the faults a test asks for). The SDK's names and values. */
#ifndef AFV_TEST_IO_H
#define AFV_TEST_IO_H
#include <psp2/types.h>
#include <psp2/rtc.h>
#define SCE_O_RDONLY 0x0001
#define SCE_O_WRONLY 0x0002
#define SCE_O_RDWR 0x0003
#define SCE_O_APPEND 0x0100
#define SCE_O_CREAT 0x0200
#define SCE_O_TRUNC 0x0400
#define SCE_SEEK_SET 0
#define SCE_SEEK_CUR 1
#define SCE_SEEK_END 2
#define SCE_S_IFDIR 0x1000
#define SCE_S_IFREG 0x2000
#define SCE_S_ISDIR(m) (((m) & 0xF000) == SCE_S_IFDIR)
#define SCE_S_ISREG(m) (((m) & 0xF000) == SCE_S_IFREG)
/* (glibc's <sys/stat.h>, when a test includes it first, maps these names to its own fields) */
#undef st_atime
#undef st_mtime
#undef st_ctime
typedef struct { unsigned st_mode; unsigned st_attr; SceOff st_size; SceDateTime st_ctime, st_atime, st_mtime; } SceIoStat;
typedef struct { SceIoStat d_stat; char d_name[256]; void *d_private; int dummy; } SceIoDirent;
SceUID sceIoOpen(const char *path, int flags, int mode);
int sceIoClose(SceUID fd);
int sceIoRead(SceUID fd, void *data, SceSize size);
int sceIoWrite(SceUID fd, const void *data, SceSize size);
SceOff sceIoLseek(SceUID fd, SceOff offset, int whence);
int sceIoMkdir(const char *path, int mode);
int sceIoRmdir(const char *path);
int sceIoGetstat(const char *path, SceIoStat *st);
int sceIoRename(const char *from, const char *to);
int sceIoRemove(const char *path);
int sceIoSyncByFd(SceUID fd, int flag);
int sceIoSync(const char *device, unsigned flag);
SceUID sceIoDopen(const char *path);
int sceIoDread(SceUID fd, SceIoDirent *dir);
int sceIoDclose(SceUID fd);
#endif
