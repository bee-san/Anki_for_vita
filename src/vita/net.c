/* Anki for Vita's network on the console (src/vita/net.h): AfvNet over SceNet. Adapted from the
 * Rubi app's settings/net.c (removed with its online features), without its AnkiConnect and LAN
 * probe parts. host/net_posix.c is the same interface over POSIX sockets. */
#include "net.h"

#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/rng.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/net/net.h>
#include <psp2/net/netctl.h>
#include <psp2/rtc.h>
#include <psp2/sysmodule.h>
#include <stdint.h>
#include <string.h>

#include "errors.h"

#define NET_POOL (256 * 1024)                   /* SceNet's memory (sceNetInit), static */
#define NETCTL_ERROR_NOT_TERMINATED 0x80412102u /* sceNetCtlInit: already initialized */
#define CONNECT_POLL_US 20000                   /* between two polls of a connect in progress */
#define DEFAULT_TIMEOUT_MS 30000
#define MAX_TIMEOUT_MS (30 * 60 * 1000)         /* (keeps the microseconds in an int) */
#define RTC_UNIX_EPOCH_S 62135596800ull         /* 0001-01-01 to 1970-01-01, in seconds */

static unsigned char net_pool[NET_POOL] __attribute__((aligned(64)));
static int net_up;
static SceUID lock = -1;                 /* guards cur_fd, cur_rid and the abort calls */
static int cur_fd = -1, cur_rid = -1;    /* the socket and the resolver in use */
static volatile int cancel_flag;

static void lock_(void)
{
    if (lock >= 0)
        sceKernelLockMutex(lock, 1, NULL);
}

static void unlock_(void)
{
    if (lock >= 0)
        sceKernelUnlockMutex(lock, 1);
}

int afv_vita_net_up(void)
{
    SceNetInitParam param;
    int rc;
    if (net_up)
        return 0;
    if ((rc = sceSysmoduleLoadModule(SCE_SYSMODULE_NET)) < 0)
        return rc;
    memset(&param, 0, sizeof(param));
    param.memory = net_pool;
    param.size = (int)sizeof(net_pool);
    param.flags = 0;
    rc = sceNetInit(&param);
    if (rc < 0 && (unsigned)rc != SCE_NET_ERROR_EBUSY) /* EBUSY: already initialized */
        return rc;
    if ((rc = sceNetCtlInit()) < 0 && (unsigned)rc != NETCTL_ERROR_NOT_TERMINATED)
        return rc;
    net_up = 1;
    return 0;
}

void afv_vita_net_term(void)
{
    if (!net_up)
        return;
    sceNetCtlTerm();
    sceNetTerm();
    sceSysmoduleUnloadModule(SCE_SYSMODULE_NET);
    net_up = 0;
}

int afv_vita_net_connected(void)
{
    int state = 0;
    return net_up && sceNetCtlInetGetState(&state) >= 0 && state == SCE_NETCTL_STATE_CONNECTED;
}

/* ---------------- cancelling ---------------- */

void afv_vita_net_cancel(void)
{
    cancel_flag = 1; /* also before the network is up: every later connect fails */
    lock_();
    if (cur_fd >= 0)
        sceNetSocketAbort(cur_fd, 0);
    if (cur_rid >= 0)
        sceNetResolverAbort(cur_rid, 0);
    unlock_();
}

void afv_vita_net_clear(void)
{
    cancel_flag = 0;
}

int afv_vita_net_cancelled(void)
{
    return cancel_flag;
}

static int net_cancelled(void *ud)
{
    (void)ud;
    return cancel_flag;
}

/* The socket becomes the one in use, unless a cancel came first (-1). */
static int track(int fd)
{
    int rc = 0;
    lock_();
    if (cancel_flag)
        rc = -1;
    else
        cur_fd = fd;
    unlock_();
    return rc;
}

/* Closed under the lock: a cancel never aborts a descriptor that was closed and reused. */
static void close_tracked(int fd)
{
    lock_();
    if (cur_fd == fd)
        cur_fd = -1;
    sceNetSocketClose(fd);
    unlock_();
}

/* ---------------- streams ---------------- */

static int clamp_len(size_t n)
{
    return n > (size_t)(1u << 30) ? (int)(1u << 30) : (int)n;
}

static int sock_send(void *ctx, const void *p, size_t n)
{
    int fd = (int)(intptr_t)ctx, r;
    if (cancel_flag)
        return AFV_E_CANCELLED;
    do
        r = sceNetSend(fd, p, (unsigned int)clamp_len(n), 0);
    while ((unsigned)r == SCE_NET_ERROR_EINTR && !cancel_flag);
    if (r > 0)
        return r;
    return cancel_flag ? AFV_E_CANCELLED : AFV_E_NET; /* (a timeout: EAGAIN after SO_SNDTIMEO) */
}

static int sock_recv(void *ctx, void *p, size_t n)
{
    int fd = (int)(intptr_t)ctx, r;
    if (cancel_flag)
        return AFV_E_CANCELLED;
    do
        r = sceNetRecv(fd, p, (unsigned int)clamp_len(n), 0);
    while ((unsigned)r == SCE_NET_ERROR_EINTR && !cancel_flag);
    if (r >= 0 && !(r == 0 && cancel_flag))
        return r; /* 0: the peer's orderly end */
    return cancel_flag ? AFV_E_CANCELLED : AFV_E_NET;
}

/* ---------------- connecting ---------------- */

static void ipv4_addr(SceNetSockaddrIn *sin, const SceNetInAddr *addr, int port)
{
    memset(sin, 0, sizeof(*sin));
    sin->sin_len = sizeof(*sin);
    sin->sin_family = SCE_NET_AF_INET;
    sin->sin_port = sceNetHtons((unsigned short)port);
    sin->sin_addr = *addr; /* (network order already) */
}

/* A non-blocking connect's state: 1 connected, 0 in progress, < 0 failed. */
static int connect_step(int fd, const SceNetSockaddrIn *sin)
{
    int ret = sceNetConnect(fd, (const SceNetSockaddr *)sin, sizeof(*sin));
    if (ret == 0 || (unsigned)ret == SCE_NET_ERROR_EISCONN)
        return 1;
    if ((unsigned)ret == SCE_NET_ERROR_EINPROGRESS || (unsigned)ret == SCE_NET_ERROR_EALREADY ||
        (unsigned)ret == SCE_NET_ERROR_EINTR)
        return 0;
    return ret;
}

/* A host name's IPv4 address within timeout_us; afv_vita_net_cancel aborts it. */
static int resolve(const char *host, SceNetInAddr *addr, int timeout_us)
{
    int rid = sceNetResolverCreate("AfvResolver", NULL, 0), ret = -1, go;
    if (rid < 0)
        return rid;
    lock_();
    go = !cancel_flag;
    if (go)
        cur_rid = rid;
    unlock_();
    if (go)
        ret = sceNetResolverStartNtoa(rid, host, addr, timeout_us, 0, 0);
    lock_();
    cur_rid = -1;
    sceNetResolverDestroy(rid);
    unlock_();
    return ret;
}

static int64_t now_us(void)
{
    return (int64_t)sceKernelGetProcessTimeWide();
}

static int vita_connect(void *ud, const char *host, int port, int timeout_ms, int io_timeout_ms, AfvStream *out)
{
    SceNetSockaddrIn sin;
    SceNetInAddr addr;
    int fd, ret, io_us, off = 0, on = 1;
    int64_t end;
    (void)ud;
    if (cancel_flag)
        return AFV_E_CANCELLED;
    if (port <= 0 || port > 65535)
        return AFV_E_NET;
    if (timeout_ms <= 0 || timeout_ms > MAX_TIMEOUT_MS)
        timeout_ms = DEFAULT_TIMEOUT_MS;
    if (io_timeout_ms <= 0 || io_timeout_ms > MAX_TIMEOUT_MS)
        io_timeout_ms = DEFAULT_TIMEOUT_MS;
    io_us = io_timeout_ms * 1000;
    end = now_us() + (int64_t)timeout_ms * 1000;
    if (afv_vita_net_up() < 0 || !afv_vita_net_connected())
        return AFV_E_NET;
    /* An IPv4 literal needs no resolver; a name gets what is left of the connect's time. */
    if (sceNetInetPton(SCE_NET_AF_INET, host, &addr) != 1) {
        int64_t left = end - now_us();
        if (left < 1000000) /* (the module load took the time: give the resolver a second) */
            left = 1000000;
        if (resolve(host, &addr, (int)left) < 0)
            return cancel_flag ? AFV_E_CANCELLED : AFV_E_NET;
    }
    ipv4_addr(&sin, &addr, port);
    if ((fd = sceNetSocket("AfvSocket", SCE_NET_AF_INET, SCE_NET_SOCK_STREAM, 0)) < 0)
        return AFV_E_NET;
    if (track(fd) < 0) {
        sceNetSocketClose(fd);
        return AFV_E_CANCELLED;
    }
    sceNetSetsockopt(fd, SCE_NET_SOL_SOCKET, SCE_NET_SO_NBIO, &on, sizeof(on));
    ret = connect_step(fd, &sin);
    while (ret == 0 && !cancel_flag && now_us() < end) {
        sceKernelDelayThread(CONNECT_POLL_US);
        ret = connect_step(fd, &sin);
    }
    if (ret != 1 || cancel_flag) {
        close_tracked(fd);
        return cancel_flag ? AFV_E_CANCELLED : AFV_E_NET;
    }
    /* Blocking from here, each read and write bounded by the I/O timeout (microseconds). */
    sceNetSetsockopt(fd, SCE_NET_SOL_SOCKET, SCE_NET_SO_NBIO, &off, sizeof(off));
    sceNetSetsockopt(fd, SCE_NET_SOL_SOCKET, SCE_NET_SO_RCVTIMEO, &io_us, sizeof(io_us));
    sceNetSetsockopt(fd, SCE_NET_SOL_SOCKET, SCE_NET_SO_SNDTIMEO, &io_us, sizeof(io_us));
    sceNetSetsockopt(fd, SCE_NET_IPPROTO_TCP, SCE_NET_TCP_NODELAY, &on, sizeof(on));
    out->ctx = (void *)(intptr_t)fd;
    out->send = sock_send;
    out->recv = sock_recv;
    return AFV_OK;
}

static void vita_close(void *ud, AfvStream *s)
{
    (void)ud;
    if (s && s->send == sock_send) {
        close_tracked((int)(intptr_t)s->ctx);
        s->ctx = (void *)(intptr_t)-1;
        s->send = NULL;
        s->recv = NULL;
    }
}

/* ---------------- entropy and clocks ---------------- */

static void vita_random(void *ud, void *buf, size_t n)
{
    unsigned char *p = (unsigned char *)buf;
    (void)ud;
    while (n) { /* sceKernelGetRandomNumber: at most 64 bytes per call */
        size_t k = n > 64 ? 64 : n;
        if (sceKernelGetRandomNumber(p, (SceSize)k) < 0) {
            /* No entropy is no TLS: stop rather than go on with predictable keys. */
            sceKernelExitProcess(70);
        }
        p += k;
        n -= k;
    }
}

static int64_t vita_unix_time(void *ud)
{
    SceRtcTick t;
    (void)ud;
    if (sceRtcGetCurrentTick(&t) < 0 || t.tick / 1000000ull <= RTC_UNIX_EPOCH_S)
        return 0;
    return (int64_t)(t.tick / 1000000ull - RTC_UNIX_EPOCH_S); /* ticks: microseconds since 0001-01-01 UTC */
}

static uint64_t vita_now_ms(void *ud)
{
    (void)ud;
    return (uint64_t)sceKernelGetProcessTimeWide() / 1000u;
}

void afv_vita_net_init(AfvNet *net)
{
    if (lock < 0)
        lock = sceKernelCreateMutex("AfvNetCancel", 0, 0, NULL);
    memset(net, 0, sizeof(*net));
    net->connect = vita_connect;
    net->close = vita_close;
    net->random = vita_random;
    net->unix_time = vita_unix_time;
    net->now_ms = vita_now_ms;
    net->cancelled = net_cancelled;
}
