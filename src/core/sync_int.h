/* The sync engine's request machinery, shared by src/core/sync.c and src/core/media.c only. */
#ifndef AFV_SYNC_INT_H
#define AFV_SYNC_INT_H

#include "sync.h"

typedef int (*AfvSyncBodyFn)(AfvSync *s, AfvSink *out, void *ud);
typedef int (*AfvSyncRespFn)(AfvSync *s, AfvJp *p, void *ud);

/* One request (version 11: a zstd body written by body, or "{}") and its JSON reply, parsed by
 * resp with a string buffer of str_cap bytes. */
int afv_sync_call(AfvSync *s, const char *method, AfvSyncBodyFn body, void *bud, AfvSyncRespFn resp, void *rud,
                  size_t str_cap);
/* The same in parts, for a reply that is not JSON (a media zip): the request's headers and body
 * (raw_len >= 0: a body of that size, else chunked) through s->body, then its reply's status and
 * its decoded body (s->zr), then the reply read to its end. */
int afv_sync_req_start(AfvSync *s, const char *method, int64_t raw_len);
int afv_sync_req_end(AfvSync *s);
int afv_sync_resp_start(AfvSync *s);
int afv_sync_resp_end(AfvSync *s);
/* The log, the screen's sentence, progress, the cancel check. */
void afv_sync_log(AfvSync *s, const char *fmt, ...);
void afv_sync_say(AfvSync *s, const char *fmt, ...);
void afv_sync_progress(AfvSync *s, int stage, uint64_t done, uint64_t total);
int afv_sync_stopped(AfvSync *s);

#endif
