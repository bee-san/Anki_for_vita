/* The Anki sync client's network on the host (src/core/netio.h over POSIX sockets), for the host
 * tool (host/sync_tool.c) and the tests. The Rubi app's is settings/net.c (SceNet). */
#include "net_posix.h"

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "errors.h"

int afv_net_posix_resolving; /* set while getaddrinfo runs (its own allocations; the tests' count) */

static int sock_send(void *ctx, const void *p, size_t n)
{
    AfvPosixNet *pn = (AfvPosixNet *)ctx;
    ssize_t k;
    if (pn->cancel && *pn->cancel)
        return AFV_E_CANCELLED;
    if (pn->fail_after >= 0 && pn->sent + (int64_t)n > pn->fail_after) {
        /* the test's cut: the connection fails part way through a request */
        if (pn->sent >= pn->fail_after)
            return AFV_E_NET;
        n = (size_t)(pn->fail_after - pn->sent);
    }
    do
        k = send(pn->fd, p, n, MSG_NOSIGNAL);
    while (k < 0 && errno == EINTR);
    if (k <= 0)
        return AFV_E_NET;
    pn->sent += k;
    return (int)k;
}

static int sock_recv(void *ctx, void *p, size_t n)
{
    AfvPosixNet *pn = (AfvPosixNet *)ctx;
    ssize_t k;
    if (pn->cancel && *pn->cancel)
        return AFV_E_CANCELLED;
    if (pn->fail_recv_after >= 0) {
        if (pn->received >= pn->fail_recv_after)
            return AFV_E_NET;
        if (pn->received + (int64_t)n > pn->fail_recv_after)
            n = (size_t)(pn->fail_recv_after - pn->received);
    }
    do
        k = recv(pn->fd, p, n, 0);
    while (k < 0 && errno == EINTR);
    if (k < 0)
        return AFV_E_NET;
    pn->received += k;
    return (int)k;
}

static int posix_connect(void *ud, const char *host, int port, int timeout_ms, int io_timeout_ms, AfvStream *out)
{
    AfvPosixNet *pn = (AfvPosixNet *)ud;
    struct addrinfo hints, *res = NULL, *ai;
    char service[8];
    int fd = -1, rc;
    if (pn->cancel && *pn->cancel)
        return AFV_E_CANCELLED;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    snprintf(service, sizeof(service), "%d", port);
    afv_net_posix_resolving = 1;
    rc = getaddrinfo(host, service, &hints, &res);
    afv_net_posix_resolving = 0;
    if (rc != 0)
        return AFV_E_NET;
    for (ai = res; ai; ai = ai->ai_next) {
        struct pollfd pfd;
        int err = 0, flags;
        socklen_t len = sizeof(err);
        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0)
            continue;
        flags = fcntl(fd, F_GETFL, 0);
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);
        rc = connect(fd, ai->ai_addr, ai->ai_addrlen);
        if (rc < 0 && errno == EINPROGRESS) {
            pfd.fd = fd;
            pfd.events = POLLOUT;
            rc = poll(&pfd, 1, timeout_ms) == 1 && getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) == 0 && !err
                     ? 0
                     : -1;
        }
        if (rc == 0) {
            struct timeval tv = {io_timeout_ms / 1000, (io_timeout_ms % 1000) * 1000};
            int one = 1;
            fcntl(fd, F_SETFL, flags);
            setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
            setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
            setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
            break;
        }
        close(fd);
        fd = -1;
    }
    afv_net_posix_resolving = 1;
    freeaddrinfo(res);
    afv_net_posix_resolving = 0;
    if (fd < 0)
        return AFV_E_NET;
    pn->fd = fd;
    pn->sent = pn->received = 0;
    pn->connects++;
    out->ctx = pn;
    out->send = sock_send;
    out->recv = sock_recv;
    return AFV_OK;
}

static void posix_close(void *ud, AfvStream *s)
{
    AfvPosixNet *pn = (AfvPosixNet *)ud;
    (void)s;
    if (pn->fd >= 0)
        close(pn->fd);
    pn->fd = -1;
}

static void posix_random(void *ud, void *buf, size_t n)
{
    uint8_t *p = (uint8_t *)buf;
    (void)ud;
    while (n) {
        ssize_t k = getrandom(p, n, 0);
        if (k <= 0) {
            if (k < 0 && errno == EINTR)
                continue;
            /* no entropy is no TLS: abort rather than continue with predictable keys */
            fprintf(stderr, "net_posix: getrandom failed\n");
            _exit(70);
        }
        p += k;
        n -= (size_t)k;
    }
}

static int64_t posix_time(void *ud)
{
    AfvPosixNet *pn = (AfvPosixNet *)ud;
    return (int64_t)time(NULL) + pn->clock_offset;
}

static uint64_t posix_now_ms(void *ud)
{
    struct timespec ts;
    (void)ud;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static int posix_cancelled(void *ud)
{
    AfvPosixNet *pn = (AfvPosixNet *)ud;
    return pn->cancel && *pn->cancel;
}

void afv_net_posix_init(AfvPosixNet *pn, AfvNet *net)
{
    memset(pn, 0, sizeof(*pn));
    pn->fd = -1;
    pn->fail_after = -1;
    pn->fail_recv_after = -1;
    memset(net, 0, sizeof(*net));
    net->ud = pn;
    net->connect = posix_connect;
    net->close = posix_close;
    net->random = posix_random;
    net->unix_time = posix_time;
    net->now_ms = posix_now_ms;
    net->cancelled = posix_cancelled;
}
