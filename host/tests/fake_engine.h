/* The host tests' engine: src/core/engine.h's functions, scripted. Each afv_sync_sign_in or
 * afv_sync_run takes the next step of the script: its progress, then (when gated) a wait for the
 * test, then its result. It records what the app passed (the server, the user, the password, the
 * arena) and keeps the account in the engine's own file through src/core/account.c (over
 * src/vita/vita_fs.c on the scripted memory card), its last sync in memory. */
#ifndef AFV_TEST_FAKE_ENGINE_H
#define AFV_TEST_FAKE_ENGINE_H
#include <stddef.h>
#include <stdint.h>
#include "engine.h"

#define AFV_FAKE_HKEY "5f3a9c0de1b2a3948576aabbccddeeff00112233"
#define AFV_FAKE_STEPS 8

typedef struct {
    int rc;                         /* what the call returns */
    int outcome, upload_ok, download_ok;
    int added, present, duplicate, rejected, done, media_up, media_down, index_keys;
    int64_t notes;
    const char *message;            /* the engine's sentence (NULL: none) */
    int steps;
    struct { int stage; uint64_t done, total; } step[6];
    int gate;                       /* wait after the steps until afv_fake_open (a stop: AFV_E_CANCELLED) */
    int save;                       /* rc 0: a sign-in stores the account, a sync its last_sync */
    size_t use;                     /* arena bytes it takes */
} AfvFakeStep;

typedef struct {
    int kind;                       /* 1: a sign-in, 2: a sync */
    int mode;
    char endpoint[AFV_ENDPOINT_MAX], user[AFV_USER_MAX], password[160];
    const char *password_at;        /* the app's buffer: wiped after, the tests check */
    size_t arena_size;
    int arena_ok;                   /* a base, 8-byte aligned, at least afv_sync_arena_bytes() */
    int stopped;                    /* it ended because ui->stopped said so */
    char trust[65];                 /* a sign-in's trust_sha256 (afv_sync_sign_in_trusting), "" for NULL */
} AfvFakeCall;

extern AfvFakeCall afv_fake_calls[AFV_FAKE_STEPS];
extern int afv_fake_ncalls, afv_fake_started;
extern size_t afv_fake_arena;       /* what afv_sync_arena_bytes says */
extern AfvPlatform afv_fake_platform;

/* The extra-roots pin, as src/core/engine.c keeps it: afv_sync_extra_roots_info reports afv_fake_roots
 * (or fails with afv_fake_roots_rc); a trusting sign-in or afv_sync_trust sets the pin, which
 * afv_sync_account_load reports (extra_roots_changed when afv_fake_roots no longer has its SHA-256),
 * for the account's host only and never AnkiWeb's. */
/* Calls of the account, extra-roots, trust or sign-out functions made while a sign-in or a sync was
 * inside the engine (engine.h: one call at a time; audit-afv-deep F1): the app must make none. */
extern int afv_fake_overlaps;
/* While a gated call waits, read the account through vita_fs in a loop, as the real engine's stages read
 * files (audit-afv-app B2's harness): afv_fake_busy_reads on, the reads made and those that failed. */
extern int afv_fake_busy_reads, afv_fake_reads, afv_fake_read_fails;
extern AfvExtraRoots afv_fake_roots;
extern int afv_fake_roots_rc, afv_fake_roots_reads;
extern int afv_fake_trust_rc;       /* what afv_sync_trust returns, before it checks anything (0: it does) */
extern int afv_fake_trust_calls;
extern char afv_fake_trusted[65];   /* the last afv_sync_trust's SHA-256, "" for NULL (off) */
extern char afv_fake_pin[65];       /* the pin: the SHA-256 the account trusts, "" for none */
/* A file of one certificate, as afv_sync_extra_roots_info gives it (sha256 set from the seed). */
void afv_fake_roots_file(int seed);

/* The Self-test page's engine checks (afv_sync_self_test): each step's result (0 passes) and the host
 * the TLS check was given. */
extern int afv_fake_selftest_rc[AFV_SELF_STEPS], afv_fake_selftest_calls;
extern char afv_fake_selftest_host[64];

/* An account on the card, as an earlier sign-in left it (the fake's host key), and its last sync. */
int afv_fake_account(const char *endpoint, const char *user, int64_t last_sync);

void afv_fake_reset(void);
void afv_fake_script(const AfvFakeStep *s);
int afv_fake_at_gate(void);
void afv_fake_open(void);

#endif
