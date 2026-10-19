/* The Vita build's engine when it has none (vita/CMakeLists.txt AFV_ENGINE=none): src/core/engine.h's
 * functions with no network at all. The account is the engine's own file, read and removed through
 * src/core/account.c over the platform's files (an account an engine build wrote reads, and Sign out
 * removes it); a sign-in or a sync says that this build cannot sync. It writes no interface.json: an
 * app that cannot add the inbox's notes does not announce the interface. */
#include <stdio.h>
#include <string.h>

#include "account.h"
#include "engine.h"
#include "errors.h"
#include "selftest.h"

static AfvPlatform platform;

int afv_engine_start(const AfvPlatform *p)
{
    if (p)
        platform = *p;
    if (platform.log)
        platform.log(platform.ud, "no sync engine in this build");
    return 0;
}

/* (last_sync stays 0: this build never syncs; an engine build keeps it in status.json) */
int afv_sync_account_load(AfvSyncAccount *a)
{
    AfvAccount acc;
    int rc;
    memset(a, 0, sizeof(*a));
    if (!platform.fs || !platform.root)
        return AFV_E_SYNC_LOCAL;
    rc = afv_account_read(platform.fs, platform.root, &acc);
    if (rc == 0) {
        a->signed_in = 1;
        memcpy(a->endpoint, acc.endpoint, sizeof(a->endpoint));
        memcpy(a->user, acc.user, sizeof(a->user));
    }
    afv_account_wipe(&acc);
    return rc < 0 ? rc : 0;
}

int afv_sync_sign_out(void)
{
    return platform.fs && platform.root ? afv_account_remove(platform.fs, platform.root) : AFV_E_SYNC_LOCAL;
}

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
    return AFV_E_NO_ENGINE;
}

/* The extra-roots pin: with no engine nothing signs in, so nothing is offered or trusted. */
int afv_sync_extra_roots_info(AfvArena *a, AfvExtraRoots *out)
{
    (void)a;
    memset(out, 0, sizeof(*out));
    return 0;
}

int afv_sync_sign_in_trusting(AfvArena *a, const char *endpoint, const char *user, const char *password,
                              const char *trust_sha256, const AfvSyncUi *ui, char *msg, size_t cap)
{
    (void)trust_sha256;
    return afv_sync_sign_in(a, endpoint, user, password, ui, msg, cap);
}

int afv_sync_trust(AfvArena *a, const char *trust_sha256)
{
    (void)a;
    (void)trust_sha256;
    return AFV_E_NO_ENGINE;
}

/* The Self-test page's engine checks: none in this build. */
int afv_sync_self_test(AfvArena *a, int step, const char *tls_host, const AfvSyncUi *ui, char *line, size_t cap)
{
    (void)a;
    (void)step;
    (void)tls_host;
    (void)ui;
    if (cap)
        snprintf(line, cap, "This build has no sync engine.");
    return AFV_E_NO_ENGINE;
}

int afv_sync_run(AfvArena *a, int mode, const AfvSyncUi *ui, AfvSyncResult *r)
{
    (void)a;
    (void)mode;
    (void)ui;
    memset(r, 0, sizeof(*r));
    r->index_keys = -1;
    strncpy(r->message, "This build of Anki for Vita has no sync engine yet: it cannot sync.", sizeof(r->message) - 1);
    return r->rc = AFV_E_NO_ENGINE;
}

size_t afv_sync_arena_bytes(void) { return 4096; }

void afv_sync_stats(AfvSyncStats *st) { memset(st, 0, sizeof(*st)); }
