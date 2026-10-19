#include "fake_engine.h"

#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "account.h"
#include "errors.h"
#include "sdk.h"

AfvFakeCall afv_fake_calls[AFV_FAKE_STEPS];
int afv_fake_ncalls, afv_fake_started;
size_t afv_fake_arena = 1024 * 1024 + 5; /* not a whole number of pages: the app rounds it up */
AfvPlatform afv_fake_platform;
static AfvFakeStep script[AFV_FAKE_STEPS];
static int script_n, script_next;
static pthread_mutex_t gate_lock = PTHREAD_MUTEX_INITIALIZER;
static int at_gate, opened;

void afv_fake_reset(void)
{
    memset(afv_fake_calls, 0, sizeof(afv_fake_calls));
    memset(script, 0, sizeof(script));
    afv_fake_ncalls = script_n = script_next = afv_fake_started = 0;
    afv_fake_arena = 1024 * 1024 + 5;
    at_gate = opened = 0;
}

void afv_fake_script(const AfvFakeStep *s)
{
    if (script_n < AFV_FAKE_STEPS)
        script[script_n++] = *s;
}

int afv_fake_at_gate(void)
{
    int g;
    pthread_mutex_lock(&gate_lock);
    g = at_gate;
    pthread_mutex_unlock(&gate_lock);
    return g;
}

void afv_fake_open(void)
{
    pthread_mutex_lock(&gate_lock);
    opened = 1;
    pthread_mutex_unlock(&gate_lock);
}

int afv_engine_start(const AfvPlatform *p)
{
    afv_fake_started++;
    if (p)
        afv_fake_platform = *p;
    return 0;
}

int afv_sync_account_load(AfvSyncAccount *a) { return afv_account_load(a); }
int afv_sync_sign_out(void) { return afv_account_sign_out(); }
size_t afv_sync_arena_bytes(void) { return afv_fake_arena; }
void afv_sync_stats(AfvSyncStats *st) { memset(st, 0, sizeof(*st)); }

static int stopped(const AfvSyncUi *ui) { return ui && ui->stopped && ui->stopped(ui->ud); }

/* The next step: its progress, its gate, the arena it takes. NULL when the script is out. */
static const AfvFakeStep *run_step(AfvArena *a, const AfvSyncUi *ui, AfvFakeCall *c, int *cancelled)
{
    const AfvFakeStep *s = script_next < script_n ? &script[script_next++] : NULL;
    *cancelled = 0;
    c->arena_size = a ? a->size : 0;
    c->arena_ok = a && a->base && !((uintptr_t)a->base & 7) && a->size >= afv_fake_arena;
    if (!s)
        return NULL;
    if (s->use && a && !afv_arena_alloc(a, s->use))
        c->arena_ok = 0;
    for (int i = 0; i < s->steps; i++)
        if (ui && ui->progress)
            ui->progress(ui->ud, s->step[i].stage, s->step[i].done, s->step[i].total);
    if (s->gate) {
        pthread_mutex_lock(&gate_lock);
        at_gate = 1;
        pthread_mutex_unlock(&gate_lock);
        for (;;) {
            int go;
            pthread_mutex_lock(&gate_lock);
            go = opened;
            pthread_mutex_unlock(&gate_lock);
            if (go)
                break;
            if (stopped(ui)) {
                *cancelled = 1;
                break;
            }
            usleep(1000);
        }
        pthread_mutex_lock(&gate_lock);
        at_gate = opened = 0;
        pthread_mutex_unlock(&gate_lock);
    }
    if (!*cancelled && stopped(ui))
        *cancelled = 1;
    c->stopped = *cancelled;
    return s;
}

int afv_sync_sign_in(AfvArena *a, const char *endpoint, const char *user, const char *password, const AfvSyncUi *ui,
                     char *msg, size_t cap)
{
    AfvFakeCall *c = afv_fake_ncalls < AFV_FAKE_STEPS ? &afv_fake_calls[afv_fake_ncalls++] : &afv_fake_calls[0];
    const AfvFakeStep *s;
    int cancelled;
    c->kind = 1;
    snprintf(c->endpoint, sizeof(c->endpoint), "%s", endpoint);
    snprintf(c->user, sizeof(c->user), "%s", user);
    snprintf(c->password, sizeof(c->password), "%s", password);
    c->password_at = password;
    msg[0] = '\0';
    if (!(s = run_step(a, ui, c, &cancelled))) {
        snprintf(msg, cap, "fake engine: no script left");
        return AFV_E_SYNC_SERVER;
    }
    if (cancelled) {
        snprintf(msg, cap, "Stopped.");
        return AFV_E_CANCELLED;
    }
    if (s->message)
        snprintf(msg, cap, "%s", s->message);
    if (!s->rc && s->save && afv_account_save(endpoint, user, AFV_FAKE_HKEY, 0) < 0) {
        snprintf(msg, cap, "The account could not be saved.");
        return AFV_E_SYNC_LOCAL;
    }
    return s->rc;
}

int afv_sync_run(AfvArena *a, int mode, const AfvSyncUi *ui, AfvSyncResult *r)
{
    AfvFakeCall *c = afv_fake_ncalls < AFV_FAKE_STEPS ? &afv_fake_calls[afv_fake_ncalls++] : &afv_fake_calls[0];
    const AfvFakeStep *s;
    int cancelled;
    memset(r, 0, sizeof(*r));
    r->index_keys = -1;
    c->kind = 2;
    c->mode = mode;
    if (!(s = run_step(a, ui, c, &cancelled))) {
        snprintf(r->message, sizeof(r->message), "fake engine: no script left");
        return r->rc = AFV_E_SYNC_SERVER;
    }
    if (cancelled)
        return r->rc = AFV_E_CANCELLED;
    r->rc = s->rc;
    r->outcome = s->outcome;
    r->upload_ok = s->upload_ok;
    r->download_ok = s->download_ok;
    r->notes_added = s->added;
    r->notes_present = s->present;
    r->notes_duplicate = s->duplicate;
    r->notes_rejected = s->rejected;
    r->notes_done = s->done;
    r->media_up = s->media_up;
    r->media_down = s->media_down;
    r->notes = s->notes;
    r->index_keys = s->index_keys;
    if (s->message)
        snprintf(r->message, sizeof(r->message), "%s", s->message);
    if (!s->rc && s->save) {
        AfvSyncAccount acc;
        char key[AFV_ACCOUNT_HKEY_MAX];
        if (afv_account_key(&acc, key) == 0 && acc.signed_in)
            afv_account_save(acc.endpoint, acc.user, key, afv_test_sdk.utc);
        memset(key, 0, sizeof(key));
    }
    return r->rc;
}
