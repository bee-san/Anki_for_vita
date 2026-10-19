/* The Vita's network for the engine (AfvPlatform.net_start): SceNet started on first use. */
#ifndef AFV_VITA_NET_H
#define AFV_VITA_NET_H

/* SceNet's memory pool (sceNetInit), for its sockets' buffers. 256 KiB: the value the bridge's Vita
 * driver uses (engine/rslib/driver/vita_main.c), for one HTTPS connection at a time (rslib syncs
 * over one); it is not measured on a console [estimate]. A static buffer, kept for the app's life. */
#define AFV_VITA_NET_POOL (256 * 1024)

/* sceSysmoduleLoadModule(SCE_SYSMODULE_NET), sceNetInit with the pool, sceNetCtlInit; once (later
 * calls return the first one's result). 0, or < 0. */
int afv_vita_net_start(void *ud);

#endif
