/* Anki for Vita's screens: four pages (Account, Sync, Inbox, About), their questions, the sign-in's
 * keyboard steps, and the worker's jobs (src/app/job.h), drawn with src/app/draw.h. src/app/main.c
 * runs it on the Vita: afv_app_init, then afv_app_frame once a frame until it returns 1, then
 * afv_app_quit. The host tests call the same three with a scripted SDK (host/tests/stubs/). */
#ifndef AFV_APP_APP_H
#define AFV_APP_APP_H
#include "engine.h"

/* The pages, in their tabs' order. */
enum { AFV_PAGE_ACCOUNT, AFV_PAGE_SYNC, AFV_PAGE_INBOX, AFV_PAGE_ABOUT, AFV_PAGE_SELFTEST /* the test build's */ };

/* At the start: the engine started with p, the font, the controls, the account read. 0, or < 0 when
 * the app cannot draw (no system font). */
int afv_app_init(const AfvPlatform *p);
/* One frame: the controls read, a finished job taken in, the screen drawn. 1: the user left. */
int afv_app_frame(void);
/* Leaving: a running sign-in, sync or count is stopped and joined, the PS button released, the
 * memory block and the font freed. */
void afv_app_quit(void);
/* The page shown (AFV_PAGE_*), and whether a question is open: for the tests. */
int afv_app_page(void);
int afv_app_asking(void);

#endif
