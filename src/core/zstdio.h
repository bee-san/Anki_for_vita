/* zstd for the Anki sync protocol (version 11 sends request and response bodies as zstd frames;
 * docs/engine.md):
 *
 * - requests: a frame of raw (stored) blocks, which any zstd decoder reads (RFC 8878 3.1.1.2),
 *   written as the body streams: no compressor is linked. Its window is AFV_ZSTDW_BLOCK bytes,
 *   so the server's decoder needs no more; the frame's size follows from the body's
 *   (afv_zstdw_frame_size), for a Content-Length known in advance;
 * - responses: zstd 1.5.7's streaming decoder in a static workspace taken from the caller's
 *   arena and sized by the frame's own window, which must be at most 2^AFV_ZSTD_WINDOW_LOG_MAX
 *   bytes (the official server's level-3 frames of an unknown size use 2 MiB): a frame that
 *   asks for more is refused with AFV_E_SYNC_TOO_LARGE before anything is allocated. */
#ifndef AFV_ZSTDIO_H
#define AFV_ZSTDIO_H

#include <stddef.h>
#include <stdint.h>

#include "arena.h"
#include "jstream.h"

#define AFV_ZSTDW_BLOCK (16u * 1024u)
#define AFV_ZSTD_WINDOW_LOG_MAX 22 /* 4 MiB */
#define AFV_ZSTDR_IN (16u * 1024u)

/* The writer: a sink (jstream.h) whose bytes become raw blocks on out. */
typedef struct {
    AfvSink sink;   /* write here */
    AfvSink *out;
    uint8_t block[AFV_ZSTDW_BLOCK];
    size_t used;
    int started;
} AfvZstdw;

void afv_zstdw_init(AfvZstdw *z, AfvSink *out);
/* The last block (empty when the body ended on a block boundary... or had no bytes). */
int afv_zstdw_finish(AfvZstdw *z);
/* The frame's size for a body of n bytes. */
uint64_t afv_zstdw_frame_size(uint64_t n);

/* The reader: decompressed bytes from a compressed source. */
typedef struct {
    int (*src)(void *ud, void *buf, size_t cap); /* > 0, 0 at the end, < 0 */
    void *ud;
    AfvArena *a;
    size_t mark;              /* the arena's mark before the workspace */
    void *ds;                 /* ZSTD_DStream (static) */
    uint8_t in[AFV_ZSTDR_IN];
    size_t in_pos, in_len;
    int src_end, frame_done;
    uint64_t out_total;
    size_t workspace;         /* its size, for the measurements */
    unsigned window_log;      /* the frame's */
} AfvZstdr;

/* Reads the frame's header from src and takes its workspace from a. AFV_OK, AFV_E_HTTP (not a
 * frame), AFV_E_SYNC_TOO_LARGE (a window over the cap), AFV_E_OOM, or src's error. */
int afv_zstdr_open(AfvZstdr *z, AfvArena *a, int (*src)(void *ud, void *buf, size_t cap), void *ud);
/* Up to n decompressed bytes: > 0, 0 at the end of the frame (and of the source), < 0. */
int afv_zstdr_read(AfvZstdr *z, void *dst, size_t n);
/* Gives the workspace back to the arena. */
void afv_zstdr_close(AfvZstdr *z);
/* afv_zstdr_read for a jstream source. */
int afv_zstdr_source(void *ud, void *buf, size_t cap);

#endif
