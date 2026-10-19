/* The network for the engine on the console (src/core/engine.h AfvPlatform.net_start): SceNet's
 * module loaded, sceNetInit with its pool, and sceNetCtlInit, once, before the first network call
 * (newlib's sockets, which the rslib bridge uses, need sceNetInit first). Only a build that links the
 * engine has it (vita/CMakeLists.txt AFV_ENGINE=rslib): the app with no engine has no network code. */
#ifndef AFV_VITA_NET_H
#define AFV_VITA_NET_H

/* SceNet's pool, a static buffer: the size the bridge's own Vita driver gives it
 * (engine/rslib/driver/vita_main.c NET_POOL) [estimate: not measured on a console]. */
#define AFV_VITA_NET_POOL (256 * 1024)

/* 0 once the network is started (again: 0 at once), or the system's error (the next call tries again). */
int afv_vita_net_start(void *ud);

#endif
