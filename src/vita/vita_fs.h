/* Anki for Vita's files on the console: src/core/fs.h's AfvFs over sceIo (src/vita/vita_fs.c).
 * host/fs_posix.c is the same interface over POSIX. At most AFV_VITA_FS_FILES files open at once
 * (a fixed table: no malloc); one thread at a time (the engine's worker). */
#ifndef AFV_VITA_FS_H
#define AFV_VITA_FS_H

#include "fs.h" /* src/core/fs.h (the include path) */

#define AFV_VITA_FS_FILES 8

void afv_vita_fs(AfvFs *fs);

#endif
