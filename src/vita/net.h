/* Anki for Vita's network on the console: src/core/netio.h's AfvNet over SceNet (src/vita/net.c).
 *
 * SceNet and SceNetCtl are loaded and initialized on the first connect (or afv_vita_net_up), never
 * at start, so an app that is never asked to sync never loads them. One connection at a time, as
 * the engine opens them. The UI thread stops a sync with afv_vita_net_cancel: it aborts the socket
 * and the resolver in use, and every later connect, send and receive fails with AFV_E_CANCELLED
 * until afv_vita_net_clear. */
#ifndef AFV_VITA_NET_H
#define AFV_VITA_NET_H

#include "netio.h"

/* Fills net (no SceNet call yet) and creates the cancel lock. Once, before any other call. */
void afv_vita_net_init(AfvNet *net);

/* Loads SceNet (sceSysmoduleLoadModule), sceNetInit on a static 256 KiB pool and sceNetCtlInit.
 * 0, or the SCE error (< 0). Idempotent. */
int afv_vita_net_up(void);
/* Terminates SceNetCtl and SceNet and unloads the module (the app's exit). */
void afv_vita_net_term(void);

/* 1 when the network is up and SceNetCtl says the Vita is connected (Wi-Fi with an address). */
int afv_vita_net_connected(void);

/* From any thread: stop the sync's network I/O now (sceNetSocketAbort, sceNetResolverAbort). */
void afv_vita_net_cancel(void);
/* Before the next sync: forget an earlier cancel. */
void afv_vita_net_clear(void);
int afv_vita_net_cancelled(void);

#endif
