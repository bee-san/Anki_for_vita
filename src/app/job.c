#include "job.h"

#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <stdio.h>
#include <string.h>

#include "applog.h"
#include "errors.h"
#include "secure_wipe.h"
#include "shell_hold.h"

#define PAGE_BYTES 4096u

/* The job's inputs (written by the main thread before the worker starts). */
static int kind, mode;
static char endpoint[AFV_ENDPOINT_MAX], user[AFV_USER_MAX];
static char trust[65]; /* a sign-in's confirmed extra-roots SHA-256, "" for none */
static char password[AFV_PASSWORD_MAX];
static AfvArena arena;
static SceUID block = -1, worker = -1, lock = -1;
static int running;
static uint64_t last_tick;
/* Shared with the worker (lock). */
static int finished, cancelled, have_progress, stage;
static uint64_t done_n, total_n, bytes_down, bytes_up;
static int files_counted;
/* The worker's result (written before it sets finished). */
static AfvJobResult result;

char *afv_job_password(void) { return password; }
void afv_job_password_wipe(void) { afv_secure_wipe(password, sizeof(password)); }

static void on_progress(void *ud, int s, uint64_t done, uint64_t total)
{
    (void)ud;
    sceKernelLockMutex(lock, 1, NULL);
    have_progress = 1;
    stage = s;
    done_n = done;
    total_n = total;
    if (s == AFV_SYNC_STAGE_DOWNLOAD && done > bytes_down)
        bytes_down = done;
    if (s == AFV_SYNC_STAGE_UPLOAD && done > bytes_up)
        bytes_up = done;
    sceKernelUnlockMutex(lock, 1);
}

static int on_stopped(void *ud)
{
    int c;
    (void)ud;
    sceKernelLockMutex(lock, 1, NULL);
    c = cancelled;
    sceKernelUnlockMutex(lock, 1);
    return c;
}

static void on_files(void *ud, int files)
{
    (void)ud;
    sceKernelLockMutex(lock, 1, NULL);
    files_counted = files;
    sceKernelUnlockMutex(lock, 1);
}

static int worker_main(SceSize args, void *argp)
{
    static const AfvSyncUi ui = {NULL, on_progress, on_stopped};
    (void)args;
    (void)argp;
    if (kind == AFV_JOB_SIGN_IN) {
        result.rc = afv_sync_sign_in_trusting(&arena, endpoint, user, password, trust[0] ? trust : NULL, &ui,
                                              result.message, sizeof(result.message));
        afv_secure_wipe(password, sizeof(password)); /* as soon as the engine is done with it */
    } else if (kind == AFV_JOB_SYNC) {
        result.rc = afv_sync_run(&arena, mode, &ui, &result.sync);
        result.sync.rc = result.rc;
        memcpy(result.message, result.sync.message, sizeof(result.message));
        result.message[sizeof(result.message) - 1] = '\0';
#ifdef AFV_TEST_BUILD
    } else if (kind == AFV_JOB_SELFTEST) {
        result.rc = afv_selftest_run(&arena, &result.selftest, on_stopped, on_files, NULL);
#endif
    } else {
        result.rc = afv_counts_read(&result.counts, on_stopped, on_files, NULL);
    }
    sceKernelLockMutex(lock, 1, NULL);
    finished = 1;
    sceKernelUnlockMutex(lock, 1);
    return 0;
}

/* The block and the PS button, for a sign-in or a sync. */
static void release(void)
{
    if (block >= 0) {
        sceKernelFreeMemBlock(block);
        block = -1;
    }
    memset(&arena, 0, sizeof(arena));
    if (kind != AFV_JOB_COUNT) /* (a sign-in, a sync, a self-test: start() took it) */
        afv_shell_hold(0, "sync");
}

static void size_words(size_t bytes, char *out, size_t cap)
{
    if (bytes >= 1024u * 1024u) {
        uint64_t tenths = ((uint64_t)bytes * 10u + 512u * 1024u) / (1024u * 1024u);
        snprintf(out, cap, "%llu.%u MB", (unsigned long long)(tenths / 10u), (unsigned)(tenths % 10u));
    } else
        snprintf(out, cap, "%u KB", (unsigned)((bytes + 1023u) / 1024u));
}

static int start(int what, char *msg, size_t cap)
{
    int rc;
    msg[0] = '\0';
    if (running) {
        snprintf(msg, cap, "Wait for the %s to end first.", kind == AFV_JOB_COUNT ? "count" : kind == AFV_JOB_SIGN_IN ? "sign-in"
                                                            : kind == AFV_JOB_SELFTEST ? "self-test" : "sync");
        return AFV_E_CANCELLED;
    }
    if (lock < 0 && (lock = sceKernelCreateMutex("AfvJob", 0, 0, NULL)) < 0) {
        snprintf(msg, cap, "Could not start (0x%08X). Nothing was changed.", (unsigned)lock);
        afv_log("job: mutex 0x%08X", (unsigned)lock);
        lock = -1;
        return AFV_E_OOM;
    }
    kind = what;
    memset(&result, 0, sizeof(result));
    if (what == AFV_JOB_SIGN_IN)
        snprintf(result.endpoint, sizeof(result.endpoint), "%s", endpoint);
    finished = cancelled = have_progress = stage = files_counted = 0;
    done_n = total_n = bytes_down = bytes_up = 0;
    if (what != AFV_JOB_COUNT) {
        size_t need = afv_sync_arena_bytes();
        size_t size = (need + PAGE_BYTES - 1) / PAGE_BYTES * PAGE_BYTES;
        void *base = NULL;
        char words[24];
        if (!size)
            size = PAGE_BYTES;
        block = sceKernelAllocMemBlock("AfvSyncArena", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, (SceSize)size, NULL);
        if (block < 0 || (rc = sceKernelGetMemBlockBase(block, &base)) < 0 || !base) {
            rc = block < 0 ? block : AFV_E_OOM;
            if (block >= 0)
                sceKernelFreeMemBlock(block);
            block = -1;
            size_words(size, words, sizeof(words));
            snprintf(msg, cap, "Not enough memory to sync: it needs %s. Nothing was changed.", words);
            afv_log("job: the %u B block refused 0x%08X", (unsigned)size, (unsigned)rc);
            kind = AFV_JOB_NONE;
            return AFV_E_OOM;
        }
        afv_arena_init(&arena, base, size);
        result.arena_size = size;
        afv_shell_hold(1, "sync");
        last_tick = sceKernelGetProcessTimeWide();
    }
    worker = sceKernelCreateThread("AfvSync", worker_main, 0x10000100, AFV_JOB_STACK, 0, 0, NULL);
    rc = worker < 0 ? worker : sceKernelStartThread(worker, 0, NULL);
    if (rc < 0) {
        if (worker >= 0)
            sceKernelDeleteThread(worker);
        worker = -1;
        release();
        snprintf(msg, cap, "Could not start (0x%08X). Nothing was changed.", (unsigned)rc);
        afv_log("job: thread 0x%08X", (unsigned)rc);
        kind = AFV_JOB_NONE;
        return rc;
    }
    running = 1;
    return 0;
}

int afv_job_sign_in(const char *ep, const char *u, const char *trust_sha256, char *msg, size_t cap)
{
    int rc;
    if (running) { /* (the running job's inputs stay as they are: audit-afv-app N2) */
        rc = start(AFV_JOB_SIGN_IN, msg, cap);
        afv_job_password_wipe();
        return rc;
    }
    snprintf(endpoint, sizeof(endpoint), "%s", ep ? ep : "");
    snprintf(user, sizeof(user), "%s", u ? u : "");
    snprintf(trust, sizeof(trust), "%s", trust_sha256 ? trust_sha256 : "");
    rc = start(AFV_JOB_SIGN_IN, msg, cap);
    if (rc < 0)
        afv_job_password_wipe();
    return rc;
}

int afv_job_sync(int m, char *msg, size_t cap)
{
    if (running)
        return start(AFV_JOB_SYNC, msg, cap); /* (says which job runs; mode stays the running one's) */
    mode = m;
    return start(AFV_JOB_SYNC, msg, cap);
}

int afv_job_count(char *msg, size_t cap) { return start(AFV_JOB_COUNT, msg, cap); }

#ifdef AFV_TEST_BUILD
int afv_job_selftest(char *msg, size_t cap) { return start(AFV_JOB_SELFTEST, msg, cap); }
#endif

void afv_job_cancel(void)
{
    if (!running)
        return;
    sceKernelLockMutex(lock, 1, NULL);
    cancelled = 1;
    sceKernelUnlockMutex(lock, 1);
}

void afv_job_state(AfvJobState *s)
{
    memset(s, 0, sizeof(*s));
    if (!running)
        return;
    sceKernelLockMutex(lock, 1, NULL);
    s->kind = kind;
    s->cancelling = cancelled;
    s->have_progress = have_progress || kind == AFV_JOB_COUNT || kind == AFV_JOB_SELFTEST;
    s->stage = stage;
    s->done = kind == AFV_JOB_COUNT || kind == AFV_JOB_SELFTEST ? (uint64_t)files_counted : done_n;
    s->total = kind == AFV_JOB_COUNT ? 0 : kind == AFV_JOB_SELFTEST ? AFV_SELFTEST_CHECKS : total_n;
    sceKernelUnlockMutex(lock, 1);
}

int afv_job_busy(void) { return running; }

static void join(void)
{
    sceKernelWaitThreadEnd(worker, NULL, NULL);
    sceKernelDeleteThread(worker);
    worker = -1;
    running = 0;
}

int afv_job_reap(AfvJobResult *out)
{
    int done;
    if (!running)
        return 0;
    sceKernelLockMutex(lock, 1, NULL);
    done = finished;
    sceKernelUnlockMutex(lock, 1);
    if (!done)
        return 0;
    join();
    result.kind = kind;
    result.mode = mode;
    result.bytes_down = bytes_down;
    result.bytes_up = bytes_up;
    result.arena_peak = arena.peak;
    release();
    afv_job_password_wipe();
    *out = result;
    kind = AFV_JOB_NONE;
    return 1;
}

void afv_job_tick(uint64_t now_us)
{
    if (!running || kind == AFV_JOB_COUNT || now_us - last_tick < AFV_SHELL_TICK_US)
        return;
    afv_shell_keep_awake();
    last_tick = now_us;
}

void afv_job_quit(void)
{
    if (running) {
        afv_job_cancel();
        join();
        afv_log("job: the app closed during a %s: stopped and joined",
                kind == AFV_JOB_SIGN_IN ? "sign-in" : kind == AFV_JOB_SYNC ? "sync" : "count");
        release();
        kind = AFV_JOB_NONE;
    }
    afv_job_password_wipe();
    if (lock >= 0) {
        sceKernelDeleteMutex(lock);
        lock = -1;
    }
}
