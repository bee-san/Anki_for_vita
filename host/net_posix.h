/* The Anki sync client's network on the host: POSIX sockets (host/net_posix.c). One connection
 * at a time, as the client opens. The tests' faults: a connection that fails after so many bytes
 * sent or received (fail_after, fail_recv_after; -1: never), a clock offset, a cancel flag. */
#ifndef AFV_NET_POSIX_H
#define AFV_NET_POSIX_H

#include <stdint.h>

#include "netio.h"

typedef struct {
    int fd;
    int64_t sent, received;   /* on the current connection */
    int64_t fail_after;       /* bytes sent on a connection before it fails, -1: never */
    int64_t fail_recv_after;  /* bytes received before it fails, -1: never */
    int64_t clock_offset;     /* seconds added to the clock */
    volatile int *cancel;
    int connects;
} AfvPosixNet;

extern int afv_net_posix_resolving;

void afv_net_posix_init(AfvPosixNet *pn, AfvNet *net);

#endif
