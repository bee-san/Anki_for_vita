/* The inbox's store (src/core/store.h) over the rslib bridge's ABI v2
 * (engine/rslib/bridge/include/afv_rslib.h). */
#ifndef AFV_STORE_RSLIB_H
#define AFV_STORE_RSLIB_H

#include "afv_rslib.h"
#include "store.h"

#include "fs.h"

typedef struct {
    rsl_ctx *ctx;
    const AfvFs *fs;       /* (remove_media: the media folder's files) */
    const char *media_dir; /* the collection's media folder */
} AfvStoreRslib;

void afv_store_rslib(AfvStoreRslib *s, AfvStore *store, rsl_ctx *ctx, const AfvFs *fs, const char *media_dir);

#endif
