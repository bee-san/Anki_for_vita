/* The Vita build's engine until the engine (src/core, bee-san/Anki_for_vita#1) is wired to the app:
 * src/core/engine.h's functions with no network at all. The account is the app's file
 * (src/app/account.c: an account written by an earlier build reads, and Sign out removes it); a
 * sign-in or a sync says that this build cannot sync. It writes no interface.json: an app that cannot
 * add the inbox's notes does not announce the interface. */
#include <string.h>

#include "account.h"
#include "engine.h"
#include "errors.h"

#ifndef AFV_E_SYNC_UNAVAILABLE
#define AFV_E_SYNC_UNAVAILABLE (-130) /* this build has no sync engine (a new number: src/core/errors.h) */
#endif

static AfvPlatform platform;

int afv_engine_start(const AfvPlatform *p)
{
    if (p)
        platform = *p;
    if (platform.log)
        platform.log(platform.ud, "no sync engine in this build");
    return 0;
}

int afv_sync_account_load(AfvSyncAccount *a) { return afv_account_load(a); }

int afv_sync_sign_out(void) { return afv_account_sign_out(); }

int afv_sync_sign_in(AfvArena *a, const char *endpoint, const char *user, const char *password, const AfvSyncUi *ui,
                     char *msg, size_t cap)
{
    (void)a;
    (void)endpoint;
    (void)user;
    (void)password;
    (void)ui;
    if (cap)
        strncpy(msg, "This build of Anki for Vita has no sync engine yet: it cannot sign in.", cap - 1)[cap - 1] = '\0';
    return AFV_E_SYNC_UNAVAILABLE;
}

int afv_sync_run(AfvArena *a, int mode, const AfvSyncUi *ui, AfvSyncResult *r)
{
    (void)a;
    (void)mode;
    (void)ui;
    memset(r, 0, sizeof(*r));
    r->index_keys = -1;
    strncpy(r->message, "This build of Anki for Vita has no sync engine yet: it cannot sync.", sizeof(r->message) - 1);
    return r->rc = AFV_E_SYNC_UNAVAILABLE;
}

size_t afv_sync_arena_bytes(void) { return 4096; }

void afv_sync_stats(AfvSyncStats *st) { memset(st, 0, sizeof(*st)); }
