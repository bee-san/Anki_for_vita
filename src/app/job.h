/* The app's one worker thread (AGENTS.md: a sync runs on a worker thread; the screen keeps drawing):
 * a sign-in or a sync through the engine (src/core/engine.h), or the Inbox page's count
 * (src/app/counts.h). One job at a time. The main thread starts it, draws its progress, cancels it and,
 * once it has ended, joins it (afv_job_reap). For a sign-in or a sync, for the whole job:
 *
 * - the engine's arena is one block of afv_sync_arena_bytes() rounded up to 4 KiB, taken with
 *   sceKernelAllocMemBlock (USER_RW) as the job starts and freed once it is joined; a refused block
 *   starts nothing ("Not enough memory to sync") and changes nothing;
 * - the PS button and the power-off menu are locked and auto-suspend is held (src/app/shell_hold.h),
 *   and released when the job is joined, or at once when it cannot start;
 * - the password (a sign-in's) is in one buffer, afv_job_password(), which the keyboard writes into:
 *   it is wiped (src/app/secure_wipe.h) as soon as afv_sync_sign_in returns, on every path, and
 *   whenever a sign-in does not start. */
#ifndef AFV_APP_JOB_H
#define AFV_APP_JOB_H
#include <stddef.h>
#include <stdint.h>
#include "engine.h"
#include "counts.h"
#include "selftest.h"

/* The worker's stack. The engine runs on it: the C engine's deepest call chain (SQLite's parser and
 * its B-tree, BearSSL's handshake, zstd's decoder, the JSON stream) is not measured yet; 256 KiB is
 * an estimate with room, the main thread's default stack on the Vita. The host tests' fake engine
 * needs little. The engine's pull request states the measured need and sets this. [estimate] */
#ifndef AFV_JOB_STACK
#define AFV_JOB_STACK (256u * 1024u)
#endif
/* A password's room, its NUL included: engine.h's AFV_PASSWORD_MAX (the keyboard takes at most this
 * many characters less one, in UTF-8 bytes). */

enum { AFV_JOB_NONE, AFV_JOB_SIGN_IN, AFV_JOB_SYNC, AFV_JOB_COUNT, AFV_JOB_SELFTEST /* the test build's */ };

typedef struct {
    int kind;                      /* the AFV_JOB_* that ended */
    int rc;                        /* its result: AFV_OK or AFV_E_* */
    int mode;                      /* a sync's AFV_SYNC_NORMAL / _FULL_DOWNLOAD / _FULL_UPLOAD */
    AfvSyncResult sync;            /* a sync's result */
    char message[AFV_MESSAGE_MAX]; /* a sign-in's sentence for the screen (a sync's: sync.message) */
    AfvCounts counts;         /* a count's */
    AfvSelftest selftest;          /* a self-test's lines */
    uint64_t bytes_down, bytes_up; /* the most a full download / upload reported */
    size_t arena_size, arena_peak; /* the block, and the most of it the engine used */
    char endpoint[AFV_ENDPOINT_MAX]; /* a sign-in's server */
} AfvJobResult;

typedef struct {
    int kind;          /* the AFV_JOB_* that runs, AFV_JOB_NONE when none */
    int cancelling;    /* Cancel was pressed */
    int have_progress; /* the engine has reported a stage */
    int stage;         /* the last AFV_SYNC_STAGE_* */
    uint64_t done, total;
} AfvJobState;

/* The buffer the keyboard writes a password into: AFV_PASSWORD_MAX bytes. */
char *afv_job_password(void);
void afv_job_password_wipe(void);

/* Starts a sign-in (endpoint "" = AnkiWeb) with the password in afv_job_password(), or a sync of a
 * mode, or a count. 0: it runs. < 0: it did not start (another job runs, the memory block was refused,
 * the thread could not start): msg says why in one sentence, nothing changed, the password wiped. */
/* trust_sha256: the extra-roots file's SHA-256 the user confirmed for this server (the engine's
 * afv_sync_sign_in_trusting), or NULL. */
int afv_job_sign_in(const char *endpoint, const char *user, const char *trust_sha256, char *msg, size_t cap);
int afv_job_sync(int mode, char *msg, size_t cap);
int afv_job_count(char *msg, size_t cap);
/* The test build's self-test (src/app/selftest.c): the engine's checks with the job's block. */
int afv_job_selftest(char *msg, size_t cap);
/* The job is asked to stop (the engine returns AFV_E_CANCELLED within a second or two of I/O). */
void afv_job_cancel(void);
void afv_job_state(AfvJobState *s);
/* A job runs or has ended and is not joined yet. */
int afv_job_busy(void);
/* 1: a job ended; it was joined, its block freed and the PS button released; out holds its result. */
int afv_job_reap(AfvJobResult *out);
/* Once a frame: keeps auto-suspend off every 10 s while a sign-in or a sync runs. */
void afv_job_tick(uint64_t now_us);
/* The app's exit: a running job is cancelled and joined, and everything released. */
void afv_job_quit(void);

#endif
