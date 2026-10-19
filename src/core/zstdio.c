#include "zstdio.h"

#include <string.h>

#include "errors.h"
#include "zstd.h"

/* ---------------- requests: raw blocks ---------------- */

/* RFC 8878 3.1.1: the magic number, a Frame_Header_Descriptor with no content size, no
 * checksum and no dictionary, and a Window_Descriptor of 2^14 bytes (exponent 4, mantissa 0). */
static const uint8_t frame_header[6] = {0x28, 0xB5, 0x2F, 0xFD, 0x00, 4 << 3};
typedef char afv_zstdw_block_is_the_window[AFV_ZSTDW_BLOCK == (1u << 14) ? 1 : -1];

static int emit_block(AfvZstdw *z, int last)
{
    uint32_t h = (uint32_t)last | 0u << 1 | (uint32_t)z->used << 3; /* Block_Type 0: Raw_Block */
    uint8_t b[3] = {(uint8_t)h, (uint8_t)(h >> 8), (uint8_t)(h >> 16)};
    if (!z->started) {
        afv_sink_put(z->out, frame_header, sizeof(frame_header));
        z->started = 1;
    }
    afv_sink_put(z->out, b, 3);
    afv_sink_put(z->out, z->block, z->used);
    z->used = 0;
    return z->out->err;
}

static int zw_write(void *ud, const void *p, size_t n)
{
    AfvZstdw *z = (AfvZstdw *)ud;
    const uint8_t *b = (const uint8_t *)p;
    while (n) {
        size_t k;
        /* a full block goes out only when more follows: the last one carries the flag */
        if (z->used == sizeof(z->block) && emit_block(z, 0) < 0)
            return z->out->err;
        k = sizeof(z->block) - z->used;
        if (k > n)
            k = n;
        memcpy(z->block + z->used, b, k);
        z->used += k;
        b += k;
        n -= k;
    }
    return 0;
}

void afv_zstdw_init(AfvZstdw *z, AfvSink *out)
{
    memset(&z->sink, 0, sizeof(z->sink));
    z->sink.write = zw_write;
    z->sink.ud = z;
    z->out = out;
    z->used = 0;
    z->started = 0;
}

int afv_zstdw_finish(AfvZstdw *z)
{
    if (z->sink.err)
        return z->sink.err;
    return emit_block(z, 1);
}

uint64_t afv_zstdw_frame_size(uint64_t n)
{
    uint64_t blocks = n ? (n + AFV_ZSTDW_BLOCK - 1) / AFV_ZSTDW_BLOCK : 1;
    return sizeof(frame_header) + 3u * blocks + n;
}

/* ---------------- responses: the streaming decoder ---------------- */

static int more_input(AfvZstdr *z)
{
    int k;
    if (z->in_pos < z->in_len || z->src_end)
        return 0;
    z->in_pos = z->in_len = 0;
    k = z->src(z->ud, z->in, sizeof(z->in));
    if (k < 0)
        return k;
    if (k == 0)
        z->src_end = 1;
    else if ((size_t)k > sizeof(z->in))
        return AFV_E_HTTP;
    else
        z->in_len = (size_t)k;
    return 0;
}

int afv_zstdr_open(AfvZstdr *z, AfvArena *a, int (*src)(void *ud, void *buf, size_t cap), void *ud)
{
    ZSTD_frameHeader fh;
    void *ws;
    size_t need, r;
    memset(z, 0, sizeof(*z));
    z->src = src;
    z->ud = ud;
    z->a = a;
    z->mark = afv_arena_mark(a);
    /* the frame's header: at most ZSTD_FRAMEHEADERSIZE_MAX (18) bytes */
    for (;;) {
        int k;
        r = ZSTD_getFrameHeader(&fh, z->in, z->in_len);
        if (ZSTD_isError(r))
            return AFV_E_HTTP;
        if (r == 0)
            break;
        if (z->in_len >= sizeof(z->in) || z->src_end)
            return AFV_E_HTTP; /* the body ends inside a frame header */
        k = src(ud, z->in + z->in_len, sizeof(z->in) - z->in_len);
        if (k < 0)
            return k;
        if (k == 0)
            z->src_end = 1;
        z->in_len += (size_t)k;
    }
    if (fh.frameType != ZSTD_frame)
        return AFV_E_HTTP;
    if (fh.windowSize > (1ull << AFV_ZSTD_WINDOW_LOG_MAX))
        return AFV_E_SYNC_TOO_LARGE; /* a window over the cap: refused before anything is allocated */
    for (z->window_log = 10; (1ull << z->window_log) < fh.windowSize; z->window_log++)
        ;
    need = ZSTD_estimateDStreamSize((size_t)fh.windowSize);
    if (!(ws = afv_arena_alloc(a, need))) {
        afv_arena_release(a, z->mark);
        return AFV_E_OOM;
    }
    z->workspace = need;
    if (!(z->ds = ZSTD_initStaticDStream(ws, need)) ||
        ZSTD_isError(ZSTD_DCtx_setParameter((ZSTD_DCtx *)z->ds, ZSTD_d_windowLogMax, AFV_ZSTD_WINDOW_LOG_MAX))) {
        afv_arena_release(a, z->mark);
        return AFV_E_HTTP;
    }
    return 0;
}

int afv_zstdr_read(AfvZstdr *z, void *dst, size_t n)
{
    ZSTD_outBuffer out = {dst, n, 0};
    if (!z->ds)
        return AFV_E_HTTP;
    while (out.pos == 0 && n) {
        ZSTD_inBuffer in;
        size_t r;
        int rc = more_input(z);
        if (rc < 0)
            return rc;
        if (z->in_pos == z->in_len && z->src_end)
            return z->frame_done ? 0 : AFV_E_HTTP; /* (cut short inside a frame) */
        in.src = z->in;
        in.size = z->in_len;
        in.pos = z->in_pos;
        r = ZSTD_decompressStream((ZSTD_DStream *)z->ds, &out, &in);
        if (ZSTD_isError(r))
            return AFV_E_HTTP;
        z->in_pos = in.pos;
        z->frame_done = r == 0;
    }
    z->out_total += out.pos;
    return (int)out.pos;
}

void afv_zstdr_close(AfvZstdr *z)
{
    if (z->a)
        afv_arena_release(z->a, z->mark);
    z->ds = NULL;
    z->a = NULL;
}

int afv_zstdr_source(void *ud, void *buf, size_t cap)
{
    return afv_zstdr_read((AfvZstdr *)ud, buf, cap > 0x40000000u ? 0x40000000u : cap);
}
