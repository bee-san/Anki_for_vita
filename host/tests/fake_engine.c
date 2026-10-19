#include "fake_engine.h"

#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "account.h"
#include "errors.h"
#include "paths.h"
#include "sdk.h"
#include "vita_fs.h"

AfvFakeCall afv_fake_calls[AFV_FAKE_STEPS];
int afv_fake_ncalls, afv_fake_started;
size_t afv_fake_arena = 1024 * 1024 + 5; /* not a whole number of pages: the app rounds it up */
AfvPlatform afv_fake_platform;
static AfvFakeStep script[AFV_FAKE_STEPS];
static int script_n, script_next;
static pthread_mutex_t gate_lock = PTHREAD_MUTEX_INITIALIZER;
static int at_gate, opened;
static AfvFs card_fs;     /* src/vita/vita_fs.c: sceIo, the scripted card's */
static int64_t last_sync; /* the engine keeps it in status.json; the fake in memory */
static int in_call; /* a sign-in, a sync or a self-test is inside the fake (under gate_lock) */
int afv_fake_selftest_rc[AFV_SELF_STEPS], afv_fake_selftest_calls;
char afv_fake_selftest_host[64];
int afv_fake_overlaps;
int afv_fake_busy_reads, afv_fake_reads, afv_fake_read_fails;
AfvExtraRoots afv_fake_roots;

static void enter(int on)
{
    pthread_mutex_lock(&gate_lock);
    in_call = on;
    pthread_mutex_unlock(&gate_lock);
}

static void overlap_check(void)
{
    pthread_mutex_lock(&gate_lock);
    afv_fake_overlaps += in_call;
    pthread_mutex_unlock(&gate_lock);
}
int afv_fake_roots_rc, afv_fake_roots_reads, afv_fake_trust_rc, afv_fake_trust_calls;
char afv_fake_trusted[65], afv_fake_pin[65];

void afv_fake_roots_file(int seed)
{
    memset(&afv_fake_roots, 0, sizeof(afv_fake_roots));
    afv_fake_roots.present = 1;
    afv_fake_roots.certs = 1;
    snprintf(afv_fake_roots.subject, sizeof(afv_fake_roots.subject), "CN=Home Sync CA %d, O=Example Home", seed);
    for (int i = 0; i < 32; i++) /* 32 hex pairs joined by ':' (95 characters) */
        snprintf(afv_fake_roots.fingerprint + i * 3, sizeof(afv_fake_roots.fingerprint) - (size_t)i * 3,
                 i < 31 ? "%02X:" : "%02X", (unsigned)((seed * 37 + i * 11) & 0xFF));
    for (int i = 0; i < 64; i++)
        afv_fake_roots.file_sha256[i] = "0123456789abcdef"[(seed * 7 + i) & 15];
    afv_fake_roots.file_sha256[64] = '\0';
}

void afv_fake_reset(void)
{
    memset(afv_fake_calls, 0, sizeof(afv_fake_calls));
    memset(script, 0, sizeof(script));
    afv_fake_ncalls = script_n = script_next = afv_fake_started = 0;
    afv_fake_arena = 1024 * 1024 + 5;
    at_gate = opened = 0;
    memset(&afv_fake_roots, 0, sizeof(afv_fake_roots));
    afv_fake_roots_rc = afv_fake_roots_reads = afv_fake_trust_rc = afv_fake_trust_calls = 0;
    afv_fake_trusted[0] = afv_fake_pin[0] = '\0';
    last_sync = 0;
    afv_fake_overlaps = in_call = 0;
    afv_fake_busy_reads = afv_fake_reads = afv_fake_read_fails = 0;
    memset(afv_fake_selftest_rc, 0, sizeof(afv_fake_selftest_rc));
    afv_fake_selftest_calls = 0;
    afv_fake_selftest_host[0] = '\0';
}

static const AfvFs *card(void)
{
    if (!card_fs.open)
        afv_vita_fs(&card_fs);
    return &card_fs;
}

static int save(const char *endpoint, const char *user)
{
    AfvAccount a;
    int rc;
    memset(&a, 0, sizeof(a));
    snprintf(a.endpoint, sizeof(a.endpoint), "%s", endpoint);
    snprintf(a.user, sizeof(a.user), "%s", user);
    snprintf(a.hkey, sizeof(a.hkey), "%s", AFV_FAKE_HKEY);
    rc = afv_account_write(card(), AFV_APP_ROOT, &a);
    afv_account_wipe(&a);
    return rc;
}

int afv_fake_account(const char *endpoint, const char *user, int64_t when)
{
    int rc = save(endpoint, user);
    if (!rc)
        last_sync = when;
    return rc;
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

/* The account's server is not AnkiWeb's (its pin can hold). */
static int own_host(const char *endpoint, char host[AFV_ENDPOINT_MAX])
{
    afv_endpoint_host(endpoint, host, AFV_ENDPOINT_MAX);
    return host[0] && !afv_host_is_ankiweb(host);
}

static int roots_are(const char *sha)
{
    return afv_fake_roots.present && afv_fake_roots.certs <= 1 && !strcmp(sha, afv_fake_roots.file_sha256);
}

int afv_sync_account_load(AfvSyncAccount *a)
{
    char host[AFV_ENDPOINT_MAX];
    AfvAccount acc;
    int rc;
    overlap_check();
    rc = afv_account_read(card(), AFV_APP_ROOT, &acc);
    memset(a, 0, sizeof(*a));
    if (rc == 0) {
        a->signed_in = 1;
        memcpy(a->endpoint, acc.endpoint, sizeof(a->endpoint));
        memcpy(a->user, acc.user, sizeof(a->user));
        a->last_sync = last_sync;
    }
    afv_account_wipe(&acc);
    if (rc < 0)
        return rc;
    rc = 0;
    if (a->signed_in && afv_fake_pin[0] && own_host(a->endpoint, host)) {
        a->extra_roots = 1;
        a->extra_roots_changed = !roots_are(afv_fake_pin);
    }
    return rc;
}

int afv_sync_sign_out(void)
{
    overlap_check();
    afv_fake_pin[0] = '\0';
    return afv_account_remove(card(), AFV_APP_ROOT);
}

int afv_sync_extra_roots_info(AfvArena *a, AfvExtraRoots *out)
{
    overlap_check();
    afv_fake_roots_reads++;
    memset(out, 0, sizeof(*out));
    if (!a || !a->base)
        return AFV_E_OOM;
    if (afv_fake_roots_rc < 0)
        return afv_fake_roots_rc;
    if (afv_fake_roots.present && afv_fake_roots.certs > 1) { /* (as the engine: only a file of one) */
        out->certs = afv_fake_roots.certs;
        return AFV_E_TLS;
    }
    *out = afv_fake_roots;
    return 0;
}

int afv_sync_trust(AfvArena *a, const char *trust_sha256)
{
    AfvSyncAccount acc;
    char host[AFV_ENDPOINT_MAX];
    overlap_check();
    afv_fake_trust_calls++;
    snprintf(afv_fake_trusted, sizeof(afv_fake_trusted), "%s", trust_sha256 ? trust_sha256 : "");
    if (!a || !a->base)
        return AFV_E_OOM;
    if (afv_fake_trust_rc)
        return afv_fake_trust_rc;
    if (afv_sync_account_load(&acc) || !acc.signed_in)
        return AFV_E_SYNC_AUTH;
    if (trust_sha256 && (!own_host(acc.endpoint, host) || !roots_are(trust_sha256)))
        return AFV_E_TLS;
    snprintf(afv_fake_pin, sizeof(afv_fake_pin), "%s", trust_sha256 ? trust_sha256 : "");
    return 0;
}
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
            if (afv_fake_busy_reads) { /* the worker's own file work, through the same file layer */
                AfvAccount acc;
                int rc = afv_account_read(card(), AFV_APP_ROOT, &acc);
                afv_account_wipe(&acc);
                pthread_mutex_lock(&gate_lock);
                afv_fake_reads++;
                afv_fake_read_fails += rc != 0;
                pthread_mutex_unlock(&gate_lock);
            } else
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
    return afv_sync_sign_in_trusting(a, endpoint, user, password, NULL, ui, msg, cap);
}

static int sign_in_body(AfvArena *a, const char *endpoint, const char *user, const char *password,
                        const char *trust_sha256, const AfvSyncUi *ui, char *msg, size_t cap)
{
    AfvFakeCall *c = afv_fake_ncalls < AFV_FAKE_STEPS ? &afv_fake_calls[afv_fake_ncalls++] : &afv_fake_calls[0];
    const AfvFakeStep *s;
    char host[AFV_ENDPOINT_MAX];
    int cancelled;
    c->kind = 1;
    snprintf(c->trust, sizeof(c->trust), "%s", trust_sha256 ? trust_sha256 : "");
    if (trust_sha256 && (!own_host(endpoint, host) || !roots_are(trust_sha256))) { /* (no network: the engine's) */
        snprintf(c->endpoint, sizeof(c->endpoint), "%s", endpoint);
        c->password_at = password;
        snprintf(msg, cap, "The certificate file is not the one you confirmed: nothing was sent.");
        return AFV_E_TLS;
    }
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
    if (!s->rc && s->save && save(endpoint, user) < 0) {
        snprintf(msg, cap, "The account could not be saved.");
        return AFV_E_SYNC_LOCAL;
    }
    if (!s->rc && s->save)
        snprintf(afv_fake_pin, sizeof(afv_fake_pin), "%s", trust_sha256 ? trust_sha256 : "");
    return s->rc;
}

static int run_body(AfvArena *a, int mode, const AfvSyncUi *ui, AfvSyncResult *r)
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
        AfvAccount acc;
        if (afv_account_read(card(), AFV_APP_ROOT, &acc) == 0)
            last_sync = afv_test_sdk.utc;
        afv_account_wipe(&acc);
    }
    return r->rc;
}

int afv_sync_sign_in_trusting(AfvArena *a, const char *endpoint, const char *user, const char *password,
                              const char *trust_sha256, const AfvSyncUi *ui, char *msg, size_t cap)
{
    int rc;
    enter(1);
    rc = sign_in_body(a, endpoint, user, password, trust_sha256, ui, msg, cap);
    enter(0);
    return rc;
}

int afv_sync_run(AfvArena *a, int mode, const AfvSyncUi *ui, AfvSyncResult *r)
{
    int rc;
    enter(1);
    rc = run_body(a, mode, ui, r);
    enter(0);
    return rc;
}

int afv_sync_self_test(AfvArena *a, int step, const char *tls_host, const AfvSyncUi *ui, char *line, size_t cap)
{
    int rc;
    (void)ui;
    enter(1);
    afv_fake_selftest_calls++;
    snprintf(afv_fake_selftest_host, sizeof(afv_fake_selftest_host), "%s", tls_host ? tls_host : "");
    rc = step < 0 || step >= AFV_SELF_STEPS ? AFV_E_PARSE : !a || !a->base ? AFV_E_OOM : afv_fake_selftest_rc[step];
    snprintf(line, cap, "fake check %d: %s.", step, rc ? "it failed" : "it passed");
    enter(0);
    return rc;
}
