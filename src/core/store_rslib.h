/* The inbox's store (src/core/store.h) over the rslib bridge's ABI v2
 * (engine/rslib/bridge/include/afv_rslib.h). */
#ifndef AFV_STORE_RSLIB_H
#define AFV_STORE_RSLIB_H

#include "afv_rslib.h"
#include "store.h"

typedef struct {
    rsl_ctx *ctx;
} AfvStoreRslib;

void afv_store_rslib(AfvStoreRslib *s, AfvStore *store, rsl_ctx *ctx);

#endif
