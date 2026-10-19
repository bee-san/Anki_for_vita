/* The test build's Self-test page (src/app/flavour.h): a list of checks, each passing or failing with
 * one sentence, run on the worker (the engine's checks with the job's arena), and Export logs.
 *
 * The checks, in order:
 *   - storage: ROOT and ROOT/private/ can be written (a probe file written and removed), and the
 *     inbox and outbox folders are there or absent (never a file in their place);
 *   - the engine's checks (afv_sync_self_test, when the engine has them): a TLS handshake with the
 *     certificate check (AFV_SELFTEST_TLS_HOST), the bundled roots (their count and pin), a scratch
 *     collection opened, a dry run of the inbox and of the duplicate index;
 *   - free memory (sceKernelGetFreeMemorySize), with the job's block taken.
 * No line holds a password, a host key, a user name, card text or vocabulary. */
#ifndef AFV_SELFTEST_H
#define AFV_SELFTEST_H

#include <stddef.h>

#include "arena.h"
#include "engine.h"

/* The engine's checks for the Self-test page (step: 0 a TLS handshake to tls_host with the certificate
 * check, 1 the bundled roots' count and pin, 2 a scratch collection opened, 3 a dry run of the inbox, 4
 * a dry run of the duplicate index): 0 passed, < 0 failed, line one sentence either way. The engine's
 * (anki-sync-c); src/app/engine_none.c's and the host tests' fake engine's; and src/app/selftest_none.c
 * for an engine that has none yet (vita/CMakeLists.txt). */
int afv_sync_self_test(AfvArena *a, int step, const char *tls_host, const AfvSyncUi *ui, char *line, size_t cap);

#define AFV_SELFTEST_CHECKS 7 /* storage, the engine's five, memory */
#define AFV_SELFTEST_LINES 8
/* The host the TLS check talks to: AnkiWeb's sync server in the Vita's test build (the owner's choice,
 * 15:32Z: a handshake and the certificate check only, no request). */
#ifndef AFV_SELFTEST_TLS_HOST
#define AFV_SELFTEST_TLS_HOST "sync.ankiweb.net"
#endif

typedef struct {
    int ok;          /* 1 passed, 0 failed */
    char name[24];   /* "Storage", "TLS", ... */
    char text[200];  /* one sentence */
} AfvSelftestLine;

typedef struct {
    int n;           /* lines run */
    int failed;      /* of them */
    AfvSelftestLine line[AFV_SELFTEST_LINES];
} AfvSelftest;

/* Runs every check into out (each one logged). stopped (may be NULL) ends it between checks. 0 when all
 * ran (whatever their results), AFV_E_CANCELLED when stopped. */
int afv_selftest_run(AfvArena *a, AfvSelftest *out, int (*stopped)(void *ud), void (*progress)(void *ud, int done),
                     void *ud);

/* Export logs: copies the log (and the one before it), status.json, a summary of the outbox (each
 * client's results by status) and the last self-test (NULL: none run) into ROOT/export/, replacing what
 * an earlier export left there. 0, or < 0 with the sentence for the page in msg. */
int afv_selftest_export(const AfvSelftest *last, char *msg, size_t cap);

#endif
