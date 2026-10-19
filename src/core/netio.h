/* The Anki sync client's transport (docs/engine.md): a byte stream (a TCP connection, or TLS
 * over one: src/core/tls.h) and the platform's network, clock and entropy. host/net_posix.c
 * implements AfvNet over POSIX sockets, src/vita/net.c over SceNet. */
#ifndef AFV_NETIO_H
#define AFV_NETIO_H

#include <stddef.h>
#include <stdint.h>

typedef struct AfvStream {
    void *ctx;
    /* Bytes written (> 0; may be fewer than n), or < 0 (AFV_E_NET, AFV_E_TLS, AFV_E_CANCELLED). */
    int (*send)(void *ctx, const void *p, size_t n);
    /* Bytes read (> 0), 0 at the peer's orderly end, or < 0 as send. */
    int (*recv)(void *ctx, void *p, size_t n);
} AfvStream;

typedef struct {
    void *ud;
    /* A TCP connection to host:port, given up after timeout_ms (the name's resolution
     * included); each later read or write gives up after io_timeout_ms. AFV_OK, AFV_E_NET or
     * AFV_E_CANCELLED. */
    int (*connect)(void *ud, const char *host, int port, int timeout_ms, int io_timeout_ms, AfvStream *out);
    void (*close)(void *ud, AfvStream *s);
    void (*random)(void *ud, void *buf, size_t n); /* cryptographic entropy */
    int64_t (*unix_time)(void *ud);                /* seconds UTC; <= 0 when unknown */
    uint64_t (*now_ms)(void *ud);                  /* a monotonic clock */
    int (*cancelled)(void *ud);                    /* may be NULL; 1: stop (AFV_E_CANCELLED) */
} AfvNet;

/* Writes all n bytes: 0, or the stream's error. */
int afv_stream_send_all(AfvStream *s, const void *p, size_t n);

#endif
