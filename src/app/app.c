/* Anki for Vita's screens (src/app/app.h). The flow of the sync questions follows AnkiDroid's
 * (third_party/README.md): a collection that cannot be merged asks which one to keep, and replacing
 * the server's asks again; a clock that is off is named with the Vita's own time; a key the server
 * no longer accepts is removed and the app asks to sign in again. */
#include "app.h"

#include <psp2/ctrl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/rtc.h>
#include <psp2/touch.h>
#include <psp2/display.h>
#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vita2d.h>

#include "account.h"
#include "applog.h"
#include "buttons_vita.h"
#include "draw.h"
#include "errors.h"
#include "counts.h"
#include "flavour.h"
#include "job.h"
#include "paths.h"
#include "secure_wipe.h"
#include "stick_scroll.h"
#include "text_entry.h"


#ifdef AFV_TEST_BUILD
static const char *const tabs[AFV_PAGES] = {"Account", "Sync", "Inbox", "About", "Self-test"};
#else
static const char *const tabs[AFV_PAGES] = {"Account", "Sync", "Inbox", "About"};
#endif
#define VERSION "v" AFV_BUILD_VERSION

/* ---------------- the layout ---------------- */
#define CARD_X 42           /* text inside a card */
#define CARD_TEXT_W 870
#define BADGE_X 760
#define BADGE_W 160
#define BADGE_H 34
/* the Account and Sync pages: their action card, then notes below it */
#define ACTION_Y AFV_CONTENT_Y
#define ACTION_H 140
#define NOTE_Y 260
#define NOTE_H 84
#define ROOTS_H 52
#define ROOTS_FULL_H 112 /* a line, the subject, the fingerprint's two lines */
#define ROOTS_WARN_H 136 /* two lines, the subject, the fingerprint's two lines */
#define HELP_Y 260
#define HELP_H 148
/* the Inbox page's rows */
#define ROW_Y AFV_CONTENT_Y
#define ROW_H 68
#define ROW_PITCH 74
#define ROWS 4
/* a question: a card over the pages' room, its buttons in a row at its foot */
#define Q_Y AFV_CONTENT_Y
#define Q_H (AFV_CONTENT_END - AFV_CONTENT_Y)
#define Q_BUTTON_Y (Q_Y + 222)
#define Q_BUTTON_H 54
#define Q_BUTTON_MIN_W 150
#define Q_BUTTON_PAD 40
#define Q_BUTTON_GAP 16
#define Q_BUTTONS_W 872    /* the row's room: the card's less 20 pixels each side */
#define Q_LABEL_PX 24

/* ---------------- the state ---------------- */
static int page;
static AfvButtons buttons;
static uint32_t previous;
static int touched;
static AfvStickScroll stick;
static AfvSyncAccount account;
static int account_rc;
/* The extra-roots file (private/extra_roots.pem): its first certificate as the engine reads it, and the
 * SHA-256 of the file the last trust question showed (the one a "Trust it" pins). */
static AfvExtraRoots roots;
static int roots_rc;
static char asked_sha[65], pending_ep[AFV_ENDPOINT_MAX];
#ifdef AFV_TEST_BUILD
static AfvSelftest selftest; /* the last self-test's lines (the test build's Self-test page) */
#endif
/* afv_sync_extra_roots_info's and afv_sync_trust's arena, taken for the call: the file (at most
 * AFV_EXTRA_ROOTS_MAX, 64 KiB) and its first certificate's DER (no larger), with room (src/core/roots.c). */
#define ROOTS_ARENA (2u * AFV_EXTRA_ROOTS_MAX + 32u * 1024u)
static int pending = -1;            /* inbox notes waiting, by listing */
static AfvCounts counts;
static int counts_valid, inbox_selected, inbox_top;
static char status[480];
static int status_error;
static char last_custom[AFV_ENDPOINT_MAX], last_user[AFV_USER_MAX];
static int last_was_custom;
static const char *last_result = "";  /* the last sync's ending: ok, full_sync_needed, cancelled, error */
static int keyboard_ran;              /* the keyboard was open this frame */

enum { Q_NONE, Q_SERVER, Q_SIGN_OUT, Q_FULL, Q_UPLOAD, Q_SIGN_IN_AGAIN, Q_TRUST, Q_ROOTS };
enum { A_CANCEL, A_ANKIWEB, A_OWN_SERVER, A_SIGN_OUT, A_DOWNLOAD, A_UPLOAD, A_REPLACE, A_SIGN_IN, A_TRUST, A_NO_TRUST,
       A_TRUST_NOW, A_UNTRUST };
typedef struct {
    int id;
    char title[64], text[640];
    int n, focus;
    int small; /* its text at 22 px, 6 lines (the trust questions) */
    int action[3];
    char label[3][40];
} Question;
static Question q;

/* The test build's verbose log (src/app/flavour.h): what the user did and what ran, by fixed names and
 * numbers only (never a typed text, a user name, a server's path or a note's content). */
#if AFV_VERBOSE
#define vlog(...) afv_log(__VA_ARGS__)
#else
#define vlog(...) ((void)0)
#endif

static void say(int error, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void say(int error, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(status, sizeof(status), fmt, ap);
    va_end(ap);
    status_error = error;
}

/* ---------------- time ---------------- */

/* Days from 1970-01-01 of a civil date, and back (H. Hinnant's algorithms). */
static int64_t days_from_civil(int64_t y, unsigned m, unsigned d)
{
    int64_t era;
    unsigned yoe, doy, doe;
    y -= m <= 2;
    era = (y >= 0 ? y : y - 399) / 400;
    yoe = (unsigned)(y - era * 400);
    doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

static void civil_from_days(int64_t z, int *y, unsigned *m, unsigned *d)
{
    int64_t era;
    unsigned doe, yoe, doy, mp;
    z += 719468;
    era = (z >= 0 ? z : z - 146096) / 146097;
    doe = (unsigned)(z - era * 146097);
    yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    mp = (5 * doy + 2) / 153;
    *d = doy - (153 * mp + 2) / 5 + 1;
    *m = mp < 10 ? mp + 3 : mp - 9;
    *y = (int)((int64_t)yoe + era * 400 + (*m <= 2));
}

/* The Vita's local time, and its offset from UTC (seconds). */
static int64_t local_now(int64_t *offset)
{
    SceDateTime t;
    SceRtcTick tick;
    int64_t local, utc = 0;
    memset(&t, 0, sizeof(t));
    sceRtcGetCurrentClockLocalTime(&t);
    local = days_from_civil(t.year, t.month, t.day) * 86400 + t.hour * 3600 + t.minute * 60 + t.second;
    if (sceRtcGetCurrentTick(&tick) >= 0 && tick.tick > 62135596800000000ull)
        utc = (int64_t)((tick.tick - 62135596800000000ull) / 1000000u);
    if (offset)
        *offset = utc ? local - utc : 0;
    return local;
}

static void time_words(int64_t local, char *out, size_t cap)
{
    int y;
    unsigned m, d;
    int64_t days = local >= 0 ? local / 86400 : (local - 86399) / 86400, s = local - days * 86400;
    civil_from_days(days, &y, &m, &d);
    snprintf(out, cap, "%04d-%02u-%02u %02u:%02u", y, m, d, (unsigned)(s / 3600), (unsigned)(s / 60 % 60));
}

/* A sync's time (seconds UTC) in the Vita's local time. */
static void utc_words(int64_t utc, char *out, size_t cap)
{
    int64_t offset;
    local_now(&offset);
    time_words(utc + offset, out, cap);
}

/* ---------------- what is on the card ---------------- */

/* 1 while any job runs (a sign-in, a sync, a self-test or a count), until it is reaped: the worker's
 * file work is then its own (engine.h: one call at a time from one worker thread; audit-afv-app B2,
 * audit-afv-deep F1), so the main thread calls nothing of the engine and the pages keep the account
 * and the extra-roots file as they last read them; reap() reads them again. */
static int engine_busy(void) { return afv_job_busy(); }

/* The extra-roots file's first certificate, for the Account page and the trust questions. */
static void read_roots(void)
{
    AfvArena a;
    void *mem;
    if (engine_busy())
        return;
    mem = malloc(ROOTS_ARENA);
    memset(&roots, 0, sizeof(roots));
    if (!mem) {
        roots_rc = AFV_E_OOM;
        return;
    }
    afv_arena_init(&a, mem, ROOTS_ARENA);
    roots_rc = afv_sync_extra_roots_info(&a, &roots);
    free(mem);
    if (roots_rc == AFV_E_TLS && roots.certs > 1) { /* (the engine's refusal of a file of several: F5) */
        roots.present = 0;
        roots_rc = 0;
    } else if (roots_rc < 0) {
        memset(&roots, 0, sizeof(roots));
        afv_log("account: the extra-roots file cannot be read: rc=%d", roots_rc);
    }
}

/* The account's pin: the file whose SHA-256 is sha trusted for its server, or none (NULL). */
static int roots_trust(const char *sha)
{
    AfvArena a;
    void *mem = malloc(ROOTS_ARENA);
    int rc;
    if (!mem)
        return AFV_E_OOM;
    afv_arena_init(&a, mem, ROOTS_ARENA);
    rc = afv_sync_trust(&a, sha);
    free(mem);
    return rc;
}

static void refresh_account(void)
{
    if (engine_busy())
        return;
    account_rc = afv_sync_account_load(&account);
    if (account_rc < 0)
        memset(&account, 0, sizeof(account));
    if (page == AFV_PAGE_ACCOUNT)
        read_roots();
}

static void host_of(const char *endpoint, char *out, size_t cap)
{
    afv_endpoint_host(endpoint && endpoint[0] ? endpoint : AFV_ANKIWEB, out, cap);
}

/* AnkiWeb, by the engine's rule (afv_host_is_ankiweb: ankiweb.net and every name under it): never a pin. */
static int ankiweb(const char *endpoint)
{
    char host[AFV_ENDPOINT_MAX];
    if (!endpoint || !endpoint[0])
        return 1;
    afv_endpoint_host(endpoint, host, sizeof(host));
    return afv_host_is_ankiweb(host);
}

/* The Account page's triangle: the pin of an account on one's own server, on or off. */
static int roots_choice(void)
{
    return account_rc >= 0 && account.signed_in && !ankiweb(account.endpoint) &&
           (account.extra_roots || roots.present || roots.certs > 1);
}

static void start_count(void)
{
    char msg[160];
    if (afv_job_busy())
        return;
    counts_valid = 0;
    if (afv_job_count(msg, sizeof(msg)) < 0)
        say(1, "%s", msg);
}

static void show(int p)
{
    page = p;
    vlog("page: %s", tabs[p]);
    if (p == AFV_PAGE_ACCOUNT || p == AFV_PAGE_SYNC)
        refresh_account();
    if (p == AFV_PAGE_SYNC)
        pending = afv_counts_waiting();
    if (p == AFV_PAGE_INBOX)
        start_count();
}

/* A count running (the Inbox page's) stops for a sign-in or a sync: at its next file. */
static void stop_count(void)
{
    AfvJobState s;
    AfvJobResult r;
    afv_job_state(&s);
    if (s.kind != AFV_JOB_COUNT)
        return;
    afv_job_cancel();
    while (afv_job_busy() && !afv_job_reap(&r))
        sceKernelDelayThread(1000);
    counts_valid = 0;
}

/* ---------------- the words ---------------- */

/* Bytes for the screen and the log: KB (1,024 B, rounded up) under a MB, else MB to the nearest tenth. */
static void size_words(uint64_t bytes, char *out, size_t cap)
{
    if (bytes >= 1024u * 1024u) {
        uint64_t tenths = (bytes * 10u + 512u * 1024u) / (1024u * 1024u);
        snprintf(out, cap, "%llu.%u MB", (unsigned long long)(tenths / 10u), (unsigned)(tenths % 10u));
    } else
        snprintf(out, cap, "%u KB", (unsigned)((bytes + 1023u) / 1024u));
}

/* What the running job does now, for the screen. */
static void stage_words(const AfvJobState *s, char *out, size_t cap)
{
    char a[24], b[24], host[AFV_ENDPOINT_MAX];
    if (s->cancelling) {
        snprintf(out, cap, "Stopping…");
        return;
    }
    if (s->kind == AFV_JOB_COUNT) {
        snprintf(out, cap, "Counting… %llu files", (unsigned long long)s->done);
        return;
    }
    if (s->kind == AFV_JOB_SELFTEST) {
        snprintf(out, cap, "Checking… %llu of %llu", (unsigned long long)s->done + 1, (unsigned long long)s->total);
        return;
    }
    if (!s->have_progress) {
        snprintf(out, cap, "%s", s->kind == AFV_JOB_SIGN_IN ? "Signing in…" : "Starting…");
        return;
    }
    switch (s->stage) {
    case AFV_SYNC_STAGE_CONNECT:
        host_of(account.signed_in ? account.endpoint : "", host, sizeof(host));
        if (s->kind == AFV_JOB_SIGN_IN || !host[0])
            snprintf(out, cap, "Connecting…");
        else
            snprintf(out, cap, "Connecting to %s…", host);
        break;
    case AFV_SYNC_STAGE_SIGN_IN: snprintf(out, cap, "Signing in…"); break;
    case AFV_SYNC_STAGE_CHECK: snprintf(out, cap, "Checking what the server needs…"); break;
    case AFV_SYNC_STAGE_INBOX:
        if (s->total)
            snprintf(out, cap, "Adding the inbox's notes… %llu of %llu", (unsigned long long)s->done,
                     (unsigned long long)s->total);
        else
            snprintf(out, cap, "Adding the inbox's notes…");
        break;
    case AFV_SYNC_STAGE_SYNC:
        if (s->total)
            snprintf(out, cap, "Syncing changes… %llu of %llu", (unsigned long long)s->done, (unsigned long long)s->total);
        else
            snprintf(out, cap, "Syncing changes… %llu", (unsigned long long)s->done);
        break;
    case AFV_SYNC_STAGE_DOWNLOAD:
    case AFV_SYNC_STAGE_UPLOAD:
        size_words(s->done, a, sizeof(a));
        size_words(s->total, b, sizeof(b));
        if (s->total)
            snprintf(out, cap, "%s the collection… %s of %s", s->stage == AFV_SYNC_STAGE_DOWNLOAD ? "Downloading" : "Uploading", a, b);
        else
            snprintf(out, cap, "%s the collection… %s", s->stage == AFV_SYNC_STAGE_DOWNLOAD ? "Downloading" : "Uploading", a);
        break;
    case AFV_SYNC_STAGE_MEDIA:
        if (s->total)
            snprintf(out, cap, "Syncing media… %llu of %llu files", (unsigned long long)s->done, (unsigned long long)s->total);
        else
            snprintf(out, cap, "Syncing media… %llu files", (unsigned long long)s->done);
        break;
    case AFV_SYNC_STAGE_INDEX: snprintf(out, cap, "Writing the duplicate index… %llu notes", (unsigned long long)s->done); break;
    default: snprintf(out, cap, "Working…"); break;
    }
}

/* A result's sentence when the engine gave none. */
static const char *rc_words(int rc)
{
    switch (rc) {
    case AFV_E_NET: return "Cannot reach the server: check the Wi-Fi and the server's address.";
    case AFV_E_TLS: return "The server's certificate was refused.";
    case AFV_E_HTTP: return "The server's reply could not be understood.";
    case AFV_E_SYNC_AUTH: return "The server did not accept the user name and password.";
    case AFV_E_SYNC_SERVER: return "The server refused.";
    case AFV_E_SYNC_CLOCK: return "This Vita's clock is off.";
    case AFV_E_SYNC_STATE: return "The two collections did not match after the sync: the next sync is a full one.";
    case AFV_E_SYNC_TOO_LARGE: return "Something is over this app's limits (see private/log.txt).";
    case AFV_E_SYNC_LOCAL: return "The Vita's copy of the collection could not be read or written (is the memory card full?).";
    case AFV_E_OOM: return "Not enough memory.";
    case AFV_E_CANCELLED: return "Stopped. Nothing was lost: the next sync goes on from here.";
    case AFV_E_NO_ENGINE: return "This build has no sync engine yet.";
    case AFV_E_BUSY: return "Another sync or sign-in is running: try again when it ends.";
    default: return "It failed (see private/log.txt).";
    }
}

/* ---------------- questions ---------------- */

static void ask(int id, const char *title, int focus)
{
    vlog("question %d: asked", id);
    memset(&q, 0, sizeof(q));
    q.id = id;
    q.focus = focus;
    snprintf(q.title, sizeof(q.title), "%s", title);
}

static void option(int action, const char *label)
{
    if (q.n < 3) {
        q.action[q.n] = action;
        snprintf(q.label[q.n], sizeof(q.label[q.n]), "%s", label);
        q.n++;
    }
}

static void ask_server(void)
{
    ask(Q_SERVER, "Sign in to", last_was_custom ? 1 : 0);
    snprintf(q.text, sizeof(q.text), "AnkiWeb, or your own Anki sync server (its https:// address). Then your user name "
             "and password: the password is sent once, for the server's key, and is not stored.");
    option(A_ANKIWEB, "AnkiWeb");
    option(A_OWN_SERVER, "My own server");
    option(A_CANCEL, "Cancel");
}

static void ask_sign_out(void)
{
    char host[AFV_ENDPOINT_MAX];
    ask(Q_SIGN_OUT, "Sign out?", 1);
    if (account_rc < 0)
        snprintf(q.text, sizeof(q.text), "The account file cannot be read. Signing out removes it and its temporary "
                 "and backup copies. This Vita's copy of the collection stays.");
    else {
        host_of(account.endpoint, host, sizeof(host));
        snprintf(q.text, sizeof(q.text), "This removes the key of %s on %s from this Vita. Its copy of the "
                 "collection stays: sign in to the same account to sync it again.", account.user, host);
    }
    option(A_SIGN_OUT, "Sign out");
    option(A_CANCEL, "Cancel");
}

static void ask_full(const AfvSyncResult *r)
{
    size_t n;
    ask(Q_FULL, "Select the collection to keep", 0);
    n = (size_t)snprintf(q.text, sizeof(q.text), "The collections cannot be combined.");
    if (r->download_ok && n < sizeof(q.text))
        n += (size_t)snprintf(q.text + n, sizeof(q.text) - n, " Download from the server replaces this Vita's copy; "
                              "the inbox's notes are added to it again after.");
    if (r->upload_ok && n < sizeof(q.text))
        snprintf(q.text + n, sizeof(q.text) - n, " Upload from this Vita replaces the server's collection: changes "
                 "other devices made since their last sync are lost.");
    if (r->download_ok)
        option(A_DOWNLOAD, "Download from the server");
    if (r->upload_ok)
        option(A_UPLOAD, "Upload from this Vita");
    option(A_CANCEL, "Cancel");
}

static void ask_upload(void)
{
    char host[AFV_ENDPOINT_MAX];
    host_of(account.endpoint, host, sizeof(host));
    ask(Q_UPLOAD, "Replace collection", 1); /* Cancel first: an upload needs an explicit second choice */
    snprintf(q.text, sizeof(q.text), "Replace the collection on %s with this Vita's? Changes other devices made "
             "since their last sync with the server are lost.", host);
    option(A_REPLACE, "Replace");
    option(A_CANCEL, "Cancel");
}

/* The file's first certificate for a trust question, in at most six lines: the server it would be
 * trusted for, the subject (cut to one line: any app can write it), the whole SHA-256 fingerprint (32
 * pairs, two lines of 16: what the user compares), and what trusting it means. */
static void roots_words(const char *host, char *out, size_t cap)
{
    char subject[80];
    size_t n = strlen(roots.fingerprint);
    if (strlen(roots.subject) > 66)
        snprintf(subject, sizeof(subject), "%.63s...", roots.subject);
    else
        snprintf(subject, sizeof(subject), "%s", roots.subject);
    snprintf(out, cap, "For %s only: private/extra_roots.pem\n%s\nSHA-256 %.*s\n%s\n"
             "Any app can write that file: trust it only if it is your server's CA.",
             host, subject, (int)(n > 47 ? 47 : n), roots.fingerprint, n > 48 ? roots.fingerprint + 48 : "");
}

/* A file of several certificates is never trusted (audit-afv-deep F5: the bridge would trust every one
 * of them, and the question can show one): the question says why and offers no "Trust it". */
static void several_words(const char *host, char *out, size_t cap)
{
    snprintf(out, cap, "private/extra_roots.pem holds %d certificates. Anki for Vita trusts a file that holds one "
             "only: your server's own CA. Leave only that one in the file, then sign in to %s again.", roots.certs,
             host);
}

/* At a sign-in to one's own server with the file there: trust it for that server, or not. */
static void ask_trust(const char *host)
{
    if (roots.certs > 1) {
        ask(Q_TRUST, "This certificate file cannot be trusted", 0);
        several_words(host, q.text, sizeof(q.text));
        asked_sha[0] = '\0';
        option(A_NO_TRUST, "Sign in without it");
        option(A_CANCEL, "Cancel");
        return;
    }
    ask(Q_TRUST, "Trust this certificate authority?", 1); /* "Don't trust it" first: trusting is a choice */
    q.small = 1;
    roots_words(host, q.text, sizeof(q.text));
    snprintf(asked_sha, sizeof(asked_sha), "%s", roots.file_sha256);
    option(A_TRUST, "Trust it");
    option(A_NO_TRUST, "Don't trust it");
    option(A_CANCEL, "Cancel");
}

/* The Account page's triangle, signed in to one's own server: stop trusting the file, trust it again
 * once it has changed, or trust it now. */
static void ask_roots(void)
{
    char host[AFV_ENDPOINT_MAX];
    host_of(account.endpoint, host, sizeof(host));
    read_roots();
    asked_sha[0] = '\0';
    if (account.extra_roots && !account.extra_roots_changed) {
        ask(Q_ROOTS, "Stop trusting the certificate?", 1);
        snprintf(q.text, sizeof(q.text), "Syncs with %s then trust only the certificate authorities built into the "
                 "app (Mozilla's). private/extra_roots.pem stays on the memory card.", host);
        option(A_UNTRUST, "Stop trusting it");
        option(A_CANCEL, "Cancel");
    } else if (roots.certs > 1) {
        ask(Q_ROOTS, "This certificate file cannot be trusted", account.extra_roots ? 1 : 0);
        several_words(host, q.text, sizeof(q.text));
        if (account.extra_roots)
            option(A_UNTRUST, "Stop trusting it");
        option(A_CANCEL, account.extra_roots ? "Cancel" : "OK");
    } else if (account.extra_roots && roots.present) {
        ask(Q_ROOTS, "The certificate file has changed: trust it?", 2);
        q.small = 1;
        roots_words(host, q.text, sizeof(q.text));
        snprintf(asked_sha, sizeof(asked_sha), "%s", roots.file_sha256);
        option(A_TRUST_NOW, "Trust it");
        option(A_UNTRUST, "Stop trusting it");
        option(A_CANCEL, "Cancel");
    } else if (account.extra_roots) {
        ask(Q_ROOTS, "The certificate file is gone", 1);
        snprintf(q.text, sizeof(q.text), "private/extra_roots.pem is not there, or holds no certificate. Syncs with %s "
                 "are refused until you stop trusting it (or put the file you trusted back).", host);
        option(A_UNTRUST, "Stop trusting it");
        option(A_CANCEL, "Cancel");
    } else if (roots.present) {
        ask(Q_ROOTS, "Trust this certificate authority?", 1);
        q.small = 1;
        roots_words(host, q.text, sizeof(q.text));
        snprintf(asked_sha, sizeof(asked_sha), "%s", roots.file_sha256);
        option(A_TRUST_NOW, "Trust it");
        option(A_CANCEL, "Cancel");
    }
}

/* ---------------- the sign-in ---------------- */

static void draw_screen(int dialog);
static void keyboard_frame(void *ud)
{
    (void)ud;
    draw_screen(1);
}

/* One keyboard step: 1 typed, else the flow ends with a sentence. */
static int type(const char *title, const char *initial, int kind, unsigned max, char *out, size_t cap,
                const char *what)
{
    AfvTextEntry e = {title, initial, kind, max};
    int rc;
    vlog("keyboard: %s", title); /* (the step's fixed title, never what is typed) */
    rc = afv_text_entry(&e, out, cap, keyboard_frame, NULL);
    vlog("keyboard: rc=%d", rc);
    keyboard_ran = 1;
    if (rc == 1)
        return 1;
    if (rc == 0)
        say(0, "Sign in cancelled. Nothing was changed.");
    else if (rc == AFV_E_TOO_LARGE)
        say(1, "That %s is too long. Nothing was changed.", what);
    else {
        say(1, "Could not open the keyboard (0x%08X). Nothing was changed.", (unsigned)rc);
        afv_log("sign in: the keyboard 0x%08X", (unsigned)rc);
    }
    return 0;
}

/* An address typed for one's own server, by the engine's one grammar (src/core/account.h
 * afv_endpoint_ok, afv_endpoint_lower; audit-afv-app F1: the host the pages show, log and pin is the one
 * the bridge connects to): https:// host [:port] [path], host [A-Za-z0-9.-] or a bracketed IPv6 literal,
 * port 1-65535, path "/" then [A-Za-z0-9._~/-]; nothing else (no user name or password, \, %, ?, #,
 * space). The scheme is taken in any letter case and written https:// (N4; never http://, in any
 * build: the engine's grammar has none), a "/" is added at the end as Anki's own settings take it, and
 * the host is stored in lower case. 1 with ep rewritten, or 0 with the reason said. */
static int starts_nocase(const char *s, const char *w)
{
    for (; *w; s++, w++)
        if (tolower((unsigned char)*s) != *w)
            return 0;
    return 1;
}

static int address_ok(char *ep, size_t cap)
{
    static const char usage[] = "Type the server's address as https://name/ (or https://name:port/path/).";
    char check[AFV_ENDPOINT_MAX + 2], out[AFV_ENDPOINT_MAX + 2];
    const char *rest, *colon;
    size_t n;
    if (starts_nocase(ep, "http://")) {
        say(1, "Only https:// addresses: the password and the server's key must be encrypted on the way.");
        return 0;
    }
    if (!starts_nocase(ep, "https://")) {
        say(1, "%s", usage);
        return 0;
    }
    rest = ep + 8;
    for (const char *c = rest; *c; c++) {
        if (*c == '@') {
            say(1, "An address cannot hold a user name or password (@): the user name is asked next.");
            return 0;
        }
        if ((unsigned char)*c <= 0x20 || (unsigned char)*c >= 0x7F) {
            say(1, "A server's address has no spaces or accented letters.");
            return 0;
        }
        if (strchr("\\%?#", *c)) {
            say(1, "A server's address cannot hold \\, %%, ? or #. %s", usage);
            return 0;
        }
    }
    n = (size_t)snprintf(check, sizeof(check), "https://%s", rest);
    if (n >= sizeof(check) - 1 || n + 1 >= cap) {
        say(1, "That address is too long. Nothing was changed.");
        return 0;
    }
    if (check[n - 1] != '/' && n > 8) { /* (the grammar's path then holds that "/") */
        check[n++] = '/';
        check[n] = '\0';
    }
    if (afv_endpoint_lower(check, out, sizeof(out)) < 0) {
        colon = strchr(check + 8, check[8] == '[' ? ']' : ':');
        if (colon && check[8] == '[')
            colon = colon[1] == ':' ? colon + 1 : NULL;
        say(1, colon ? "The port after ':' is a number from 1 to 65535. %s" : "%s", usage);
        return 0;
    }
    if (strlen(out) + 1 > cap || strlen(out) >= AFV_ENDPOINT_MAX) {
        say(1, "That address is too long. Nothing was changed.");
        return 0;
    }
    snprintf(ep, cap, "%s", out);
    return 1;
}

/* The user name, the password, then the sign-in job (trust_sha256: the extra-roots file the user
 * chose to trust for this server, or NULL). */
static void sign_in_rest(int own, const char *ep, const char *trust_sha256)
{
    char user[AFV_USER_MAX], msg[AFV_MESSAGE_MAX];
    last_was_custom = own;
    if (!type(own ? "User name" : "AnkiWeb e-mail address", last_user, AFV_TEXT_MAIL, AFV_USER_MAX - 1, user,
              sizeof(user), "user name"))
        return;
    if (!user[0]) {
        say(1, "Type a user name. Nothing was changed.");
        return;
    }
    snprintf(last_user, sizeof(last_user), "%s", user);
    if (!type("Password", NULL, AFV_TEXT_PASSWORD, AFV_PASSWORD_MAX - 1, afv_job_password(), AFV_PASSWORD_MAX,
              "password")) {
        afv_job_password_wipe();
        return;
    }
    if (!afv_job_password()[0]) {
        afv_job_password_wipe();
        say(1, "Type the password. Nothing was changed.");
        return;
    }
    if (afv_job_sign_in(ep, user, trust_sha256, msg, sizeof(msg)) < 0) /* the password is wiped either way */
        say(1, "%s", msg);
    else
        say(0, "%s", "");
}

static void sign_in_flow(int own)
{
    char ep[AFV_ENDPOINT_MAX], host[AFV_ENDPOINT_MAX];
    ep[0] = '\0';
    stop_count();
    if (own) {
        if (!type("Your sync server's address", last_custom[0] ? last_custom : "https://", AFV_TEXT_URL,
                  AFV_ENDPOINT_MAX - 2, ep, sizeof(ep), "address") ||
            !address_ok(ep, sizeof(ep)))
            return;
        snprintf(last_custom, sizeof(last_custom), "%s", ep);
        last_was_custom = 1;
        /* a self-hosted server's own CA: trusted for this server only if the user says so, never for AnkiWeb */
        if (!ankiweb(ep)) {
            read_roots();
            if (roots.present || roots.certs > 1) {
                afv_endpoint_host(ep, host, sizeof(host));
                snprintf(pending_ep, sizeof(pending_ep), "%s", ep);
                ask_trust(host);
                return;
            }
        }
    }
    sign_in_rest(own, ep, NULL);
}

/* ---------------- the jobs ---------------- */

static void start_sync(int mode)
{
    char msg[160];
    stop_count();
    refresh_account();
    if (account_rc < 0) {
        say(1, "The account file cannot be read: sign out on the Account page, then sign in again.");
        return;
    }
    if (!account.signed_in) {
        say(1, "Sign in on the Account page first.");
        return;
    }
    if (account.extra_roots_changed) { /* (the engine refuses it too, with no network call) */
        say(1, "private/extra_roots.pem has changed since you trusted it: on the Account page, trust it again or "
            "stop trusting it (\xE2\x96\xB3).");
        return;
    }
    if (afv_job_sync(mode, msg, sizeof(msg)) < 0)
        say(1, "%s", msg);
    else
        say(0, "%s", "");
}

static void sign_out(void)
{
    int rc;
    stop_count();
    rc = afv_sync_sign_out();
    afv_log("sign out: rc=%d", rc);
    refresh_account();
    if (rc < 0)
        say(1, "Could not remove every file of the account (see private/log.txt). Sign out again.");
    else
        say(0, "Signed out. This Vita's copy of the collection stays.");
}

/* The account's pin on (the file whose SHA-256 the question showed) or off (NULL). */
static void set_trust(const char *sha)
{
    char host[AFV_ENDPOINT_MAX];
    int rc;
    stop_count();
    rc = roots_trust(sha);
    afv_log("account: extra roots %s rc=%d", sha ? "trusted" : "no longer trusted", rc);
    refresh_account();
    host_of(account.endpoint, host, sizeof(host));
    if (rc == AFV_E_TLS)
        say(1, "private/extra_roots.pem changed again (or is gone): nothing was changed. Look at it again.");
    else if (rc < 0)
        say(1, "Nothing was changed: %s", rc_words(rc));
    else if (sha)
        say(0, "private/extra_roots.pem is trusted for %s.", host);
    else
        say(0, "private/extra_roots.pem is no longer trusted: syncs use the app's own certificate authorities.");
}

static void note_counts(const AfvSyncResult *s, char *out, size_t cap)
{
    out[0] = '\0';
    if (s->notes_added + s->notes_present + s->notes_duplicate + s->notes_rejected == 0)
        return;
    snprintf(out, cap, " Inbox: %d added, %d already there, %d duplicate, %d rejected.", s->notes_added,
             s->notes_present, s->notes_duplicate, s->notes_rejected);
}

static void sync_done(const AfvJobResult *r)
{
    const AfvSyncResult *s = &r->sync;
    char down[24], up[24], extra[120], host[AFV_ENDPOINT_MAX], now[24];
    const char *msg = r->message[0] ? r->message : NULL;
    static const char *const modes[] = {"normal", "download", "upload"};
    size_words(r->bytes_down, down, sizeof(down));
    size_words(r->bytes_up, up, sizeof(up));
    afv_log("sync: mode=%s rc=%d outcome=%d added=%d present=%d duplicate=%d rejected=%d done=%d pending=%d, %s down, "
            "%s up, %d media up, %d media down, %lld notes, index keys %d, arena peak %u of %u B",
            r->mode >= 0 && r->mode <= 2 ? modes[r->mode] : "?", r->rc, s->outcome, s->notes_added, s->notes_present,
            s->notes_duplicate, s->notes_rejected, s->notes_done, s->notes_pending, down, up, s->media_up, s->media_down,
            (long long)s->notes, s->index_keys, (unsigned)r->arena_peak, (unsigned)r->arena_size);
    refresh_account();
    pending = afv_counts_waiting();
    counts_valid = 0;
    if (page == AFV_PAGE_INBOX) /* the results changed: counted again */
        start_count();
    note_counts(s, extra, sizeof(extra));
    if (r->rc == AFV_OK && s->outcome == AFV_SYNC_FULL_REQUIRED) {
        last_result = "full_sync_needed";
        if (s->download_ok || s->upload_ok) {
            ask_full(s);
            say(0, "%s", msg ? msg : "");
        } else
            say(1, "%s", msg ? msg : "The server needs a full sync, but neither direction is possible now.");
        return;
    }
    if (r->rc == AFV_OK) {
        last_result = "ok";
        say(0, "%s%s", msg ? msg : s->outcome == AFV_SYNC_NO_CHANGES ? "Already in step: nothing to sync." : "Synced.",
            extra);
        return;
    }
    last_result = r->rc == AFV_E_CANCELLED ? "cancelled" : "error";
    if (r->rc == AFV_E_SYNC_AUTH) {
        /* as AnkiDroid: a key the server refuses goes, and the app asks to sign in again */
        int rc = afv_sync_sign_out();
        afv_log("sync: the key was refused; sign out rc=%d", rc);
        refresh_account();
        ask(Q_SIGN_IN_AGAIN, "Sign in again", 0);
        snprintf(q.text, sizeof(q.text), "%s %s", msg ? msg : rc_words(r->rc),
                 rc < 0 ? "The key could not be removed from this Vita (see private/log.txt)."
                        : "The server no longer accepts this Vita's key, so it was removed. Sign in again to sync.");
        option(A_SIGN_IN, "Sign in");
        option(A_CANCEL, "Cancel");
        say(1, "%s", msg ? msg : rc_words(r->rc));
        return;
    }
    if (r->rc == AFV_E_SYNC_CLOCK) {
        int64_t offset;
        time_words(local_now(&offset), now, sizeof(now));
        say(1, "%s Check the date and time in the Settings app (Date & Time): this Vita's clock says %s.",
            msg ? msg : rc_words(r->rc), now);
        return;
    }
    host_of(account.endpoint, host, sizeof(host));
    say(r->rc != AFV_E_CANCELLED, "%s%s", msg ? msg : rc_words(r->rc), extra);
}

static void sign_in_done(const AfvJobResult *r)
{
    char host[AFV_ENDPOINT_MAX];
    host_of(r->endpoint, host, sizeof(host));
    afv_log("sign in: server %s rc=%d, arena peak %u of %u B", host, r->rc, (unsigned)r->arena_peak,
            (unsigned)r->arena_size);
    refresh_account();
    if (r->rc == AFV_OK) {
        if (account.signed_in)
            say(0, "Signed in as %s (%s). Sync now on the Sync page.", account.user, host);
        else
            say(1, "Signed in, but the account could not be read back (see private/log.txt).");
        return;
    }
    if (r->rc == AFV_E_SYNC_CLOCK) {
        char now[24];
        time_words(local_now(NULL), now, sizeof(now));
        say(1, "%s Check the date and time in the Settings app (Date & Time): this Vita's clock says %s.",
            r->message[0] ? r->message : rc_words(r->rc), now);
        return;
    }
    say(r->rc != AFV_E_CANCELLED, "%s", r->message[0] ? r->message : r->rc == AFV_E_CANCELLED ? "Sign in stopped. Nothing was changed." : rc_words(r->rc));
}

static void reap(void)
{
    AfvJobResult r;
    if (!afv_job_reap(&r))
        return;
    if (r.kind == AFV_JOB_SIGN_IN)
        sign_in_done(&r);
    else if (r.kind == AFV_JOB_SYNC)
        sync_done(&r);
#ifdef AFV_TEST_BUILD
    else if (r.kind == AFV_JOB_SELFTEST) {
        selftest = r.selftest;
        refresh_account();
        if (r.rc == AFV_E_CANCELLED)
            say(0, "Self-test stopped after %d checks.", selftest.n);
        else
            say(selftest.failed > 0, "Self-test: %d of %d passed. %s: export the logs for the owner.",
                selftest.n - selftest.failed, selftest.n, "\xE2\x96\xA1");
    }
#endif
    else {
        refresh_account(); /* (kept as it was while the count ran) */
        counts = r.counts;
        counts_valid = r.rc == AFV_OK;
        afv_log("inbox: %d apps (%d more), %d entries read, rc=%d%s", r.counts.clients, r.counts.more_clients,
                r.counts.files, r.rc, r.counts.truncated ? ", stopped at the limit" : "");
        if (r.rc < 0 && r.rc != AFV_E_CANCELLED)
            say(1, "The inbox could not be read (see private/log.txt).");
        if (inbox_selected >= counts.clients)
            inbox_selected = counts.clients ? counts.clients - 1 : 0;
    }
}

/* ---------------- input ---------------- */

static void choose(int action)
{
    int was = q.id;
    vlog("question %d: answer %d", was, action);
    memset(&q, 0, sizeof(q));
    switch (action) {
    case A_ANKIWEB: sign_in_flow(0); break;
    case A_OWN_SERVER: sign_in_flow(1); break;
    case A_SIGN_OUT: sign_out(); break;
    case A_DOWNLOAD: start_sync(AFV_SYNC_FULL_DOWNLOAD); break;
    case A_UPLOAD: ask_upload(); break;
    case A_REPLACE: start_sync(AFV_SYNC_FULL_UPLOAD); break;
    case A_SIGN_IN: ask_server(); break;
    case A_TRUST: sign_in_rest(1, pending_ep, asked_sha); break;
    case A_NO_TRUST: sign_in_rest(1, pending_ep, NULL); break;
    case A_TRUST_NOW: set_trust(asked_sha); break;
    case A_UNTRUST: set_trust(NULL); break;
    default:
        if (was == Q_FULL || was == Q_UPLOAD)
            say(0, "Nothing was changed. The next sync asks again.");
        else if (was == Q_SERVER || was == Q_TRUST)
            say(0, "Sign in cancelled. Nothing was changed.");
        else if (was == Q_ROOTS)
            say(0, "Nothing was changed.");
        else if (was == Q_SIGN_OUT)
            say(0, "Still signed in. Nothing was changed.");
        break;
    }
}

/* The question's buttons: each as wide as its label (and its padding), the row centred; a row too
 * wide for the card gets equal widths. */
static void question_buttons(int x[3], int w[3])
{
    int total = (q.n - 1) * Q_BUTTON_GAP, at;
    for (int i = 0; i < q.n; i++) {
        w[i] = afv_text_width(Q_LABEL_PX, q.label[i]) + Q_BUTTON_PAD;
        if (w[i] < Q_BUTTON_MIN_W)
            w[i] = Q_BUTTON_MIN_W;
        total += w[i];
    }
    if (total > Q_BUTTONS_W) {
        for (int i = 0; i < q.n; i++)
            w[i] = (Q_BUTTONS_W - (q.n - 1) * Q_BUTTON_GAP) / q.n;
        total = Q_BUTTONS_W;
    }
    at = 24 + (912 - total) / 2;
    for (int i = 0; i < q.n; i++) {
        x[i] = at;
        at += w[i] + Q_BUTTON_GAP;
    }
}

static void question_input(uint32_t pressed, int tx, int ty)
{
    if (pressed & SCE_CTRL_LEFT && q.focus > 0)
        q.focus--;
    if (pressed & SCE_CTRL_RIGHT && q.focus + 1 < q.n)
        q.focus++;
    if (ty >= Q_BUTTON_Y && ty < Q_BUTTON_Y + Q_BUTTON_H) {
        int x[3], w[3];
        question_buttons(x, w);
        for (int i = 0; i < q.n; i++)
            if (tx >= x[i] && tx < x[i] + w[i]) {
                choose(q.action[i]);
                return;
            }
    }
    if (pressed & buttons.enter) {
        choose(q.action[q.focus]);
        return;
    }
    if (pressed & buttons.cancel)
        choose(A_CANCEL);
}

static int tab_at(int x, int y)
{
    if (y < AFV_TAB_Y || y >= AFV_TAB_Y + AFV_TAB_H || x < 24)
        return -1;
    if ((x - 24) % AFV_TAB_PITCH >= AFV_TAB_W || (x - 24) / AFV_TAB_PITCH >= AFV_PAGES)
        return -1;
    return (x - 24) / AFV_TAB_PITCH;
}

static void inbox_move(int to)
{
    if (!counts.clients)
        return;
    inbox_selected = to;
    if (inbox_selected < inbox_top)
        inbox_top = inbox_selected;
    if (inbox_selected >= inbox_top + ROWS)
        inbox_top = inbox_selected - ROWS + 1;
}

/* 1: leave the app */
static int page_input(uint32_t pressed, int move, int tx, int ty)
{
    AfvJobState s;
    int tab = tx >= 0 ? tab_at(tx, ty) : -1;
    afv_job_state(&s);
    if (pressed & buttons.cancel) {
        if (s.kind == AFV_JOB_SIGN_IN || s.kind == AFV_JOB_SYNC || s.kind == AFV_JOB_SELFTEST) {
            afv_job_cancel();
            return 0;
        }
        return 1; /* a count stops as the app leaves (afv_app_quit) */
    }
    if (pressed & SCE_CTRL_SELECT)
        tab = (page + 1) % AFV_PAGES;
    if (tab >= 0) {
        if (tab != page) {
            afv_stick_latch(&stick);
            show(tab);
        }
        return 0;
    }
    if (pressed & SCE_CTRL_START)
        show(page);
    int busy = s.kind == AFV_JOB_SIGN_IN || s.kind == AFV_JOB_SYNC || s.kind == AFV_JOB_SELFTEST;
    int act = (pressed & buttons.enter) || (tx >= 24 && tx < 936 && ty >= ACTION_Y && ty < ACTION_Y + ACTION_H);
    switch (page) {
    case AFV_PAGE_ACCOUNT:
        if (act && !busy) {
            if (account.signed_in || account_rc < 0)
                ask_sign_out();
            else
                ask_server();
        } else if ((pressed & SCE_CTRL_TRIANGLE) && !busy && roots_choice()) {
            stop_count();
            ask_roots();
        }
        break;
    case AFV_PAGE_SYNC:
        if (act && !busy)
            start_sync(AFV_SYNC_NORMAL);
        break;
#ifdef AFV_TEST_BUILD
    case AFV_PAGE_SELFTEST:
        if (act && !busy) {
            char msg[160];
            stop_count();
            if (afv_job_selftest(msg, sizeof(msg)) < 0)
                say(1, "%s", msg);
            else
                say(0, "%s", "");
        } else if ((pressed & SCE_CTRL_SQUARE) && !busy) {
            char msg[200];
            int rc;
            stop_count(); /* (the export counts the outbox itself) */
            rc = afv_selftest_export(&selftest, msg, sizeof(msg));
            say(rc < 0, "%s", msg);
        }
        break;
#endif
    case AFV_PAGE_INBOX:
        if (counts_valid && counts.clients) {
            if (pressed & SCE_CTRL_UP)
                inbox_move((inbox_selected + counts.clients - 1) % counts.clients);
            else if (pressed & SCE_CTRL_DOWN)
                inbox_move((inbox_selected + 1) % counts.clients);
            else if (move)
                inbox_move(afv_stick_step(inbox_selected, counts.clients, move));
            if (ty >= ROW_Y && ty < ROW_Y + ROWS * ROW_PITCH && tx >= 24 && tx < 936 && (ty - ROW_Y) % ROW_PITCH < ROW_H &&
                inbox_top + (ty - ROW_Y) / ROW_PITCH < counts.clients)
                inbox_move(inbox_top + (ty - ROW_Y) / ROW_PITCH);
        }
        break;
    default: break;
    }
    return 0;
}

/* ---------------- drawing ---------------- */

static void draw_question(void)
{
    afv_card(Q_Y, Q_H, 1);
    afv_wrapped(CARD_X, Q_Y + 40, CARD_TEXT_W, AFV_WHITE, 28, 30, 1, q.title);
    if (q.small) /* six lines, to y 312 */
        afv_wrapped(CARD_X, Q_Y + 80, CARD_TEXT_W, AFV_DIM, 22, 24, 6, q.text);
    else /* to y 300, above the buttons */
        afv_wrapped(CARD_X, Q_Y + 80, CARD_TEXT_W, AFV_DIM, 24, 27, 5, q.text);
    int x[3], w[3];
    question_buttons(x, w);
    for (int i = 0; i < q.n; i++) {
        int focus = i == q.focus, lw = afv_text_width(Q_LABEL_PX, q.label[i]);
        afv_rect(x[i], Q_BUTTON_Y, w[i], Q_BUTTON_H, focus ? AFV_ACCENT : AFV_BG);
        if (lw <= w[i] - 16)
            afv_centered(x[i], Q_BUTTON_Y + Q_BUTTON_H / 2 + 9, w[i], focus ? AFV_BG : AFV_WHITE, Q_LABEL_PX, q.label[i]);
        else /* (a row too wide: the label cut) */
            afv_wrapped(x[i] + 8, Q_BUTTON_Y + Q_BUTTON_H / 2 + 9, w[i] - 16, focus ? AFV_BG : AFV_WHITE, Q_LABEL_PX, 26, 1,
                        q.label[i]);
    }
}

/* The certificate's subject and SHA-256 fingerprint (two lines of 16 pairs), from y. */
static void roots_lines(int y)
{
    size_t n = strlen(roots.fingerprint);
    char line[80];
    afv_wrapped(CARD_X, y, CARD_TEXT_W, AFV_WHITE, 20, 22, 1, roots.subject);
    snprintf(line, sizeof(line), "SHA-256 %.*s", (int)(n > 47 ? 47 : n), roots.fingerprint);
    afv_text(CARD_X, y + 22, AFV_DIM, 20, line);
    afv_text(CARD_X + 86, y + 44, AFV_DIM, 20, n > 48 ? roots.fingerprint + 48 : "");
}

/* The extra-roots file on the Account page (AGENTS.md, Security: the screen says when it is in use,
 * and shows the CA's subject and SHA-256; the user turns it on for one server). */
static void draw_roots(int y)
{
    char line[AFV_ENDPOINT_MAX + 96], host[AFV_ENDPOINT_MAX]; /* (room for the longest host) */
    host_of(account.endpoint, host, sizeof(host));
    if (account.extra_roots && !account.extra_roots_changed) {
        afv_card(y, ROOTS_FULL_H, 0);
        snprintf(line, sizeof(line), "CA in use for %s: private/extra_roots.pem", host);
        afv_wrapped(CARD_X, y + 30, CARD_TEXT_W, AFV_ACCENT, 22, 24, 1, line);
        roots_lines(y + 56);
    } else if (account.extra_roots && roots.certs > 1) {
        afv_card(y, ROOTS_H + 24, 0);
        snprintf(line, sizeof(line), "private/extra_roots.pem changed since you trusted it and now holds %d certificates: "
                 "syncs are refused until you stop trusting it (\xE2\x96\xB3).", roots.certs);
        afv_wrapped(CARD_X, y + 30, CARD_TEXT_W, AFV_OFF, 22, 24, 2, line);
    } else if (account.extra_roots) {
        afv_card(y, roots.present ? ROOTS_WARN_H : ROOTS_H + 24, 0);
        afv_wrapped(CARD_X, y + 30, CARD_TEXT_W, AFV_OFF, 22, 24, 2,
                    roots.present ? "private/extra_roots.pem changed since you trusted it: syncs are refused until you "
                                    "trust it again or stop (\xE2\x96\xB3). It now holds:"
                                  : "private/extra_roots.pem is gone since you trusted it: syncs are refused until you "
                                    "stop trusting it (\xE2\x96\xB3).");
        if (roots.present)
            roots_lines(y + 80);
    } else if (roots.certs > 1 && account.signed_in && !ankiweb(account.endpoint)) {
        afv_card(y, ROOTS_H + 24, 0);
        snprintf(line, sizeof(line), "private/extra_roots.pem holds %d certificates: only a file of one can be trusted "
                 "(\xE2\x96\xB3).", roots.certs);
        afv_wrapped(CARD_X, y + 30, CARD_TEXT_W, AFV_OFF, 22, 24, 2, line);
    } else if (roots.present && account.signed_in && !ankiweb(account.endpoint)) {
        afv_card(y, ROOTS_FULL_H, 0);
        snprintf(line, sizeof(line), "Not trusted for %s (\xE2\x96\xB3): private/extra_roots.pem", host);
        afv_wrapped(CARD_X, y + 30, CARD_TEXT_W, AFV_WHITE, 22, 24, 1, line);
        roots_lines(y + 56);
    } else if (roots.present) {
        afv_card(y, ROOTS_H, 0);
        afv_wrapped(CARD_X, y + 32, CARD_TEXT_W, AFV_DIM, 20, 22, 1,
                    account.signed_in ? "private/extra_roots.pem is there; it is never used for AnkiWeb."
                                      : "private/extra_roots.pem is there: a sign-in to your server asks about it.");
    } else if (roots.certs > 1) {
        afv_card(y, ROOTS_H, 0);
        snprintf(line, sizeof(line), "private/extra_roots.pem holds %d certificates: it can never be trusted.", roots.certs);
        afv_wrapped(CARD_X, y + 32, CARD_TEXT_W, AFV_OFF, 20, 22, 1, line);
    } else if (roots_rc < 0) {
        afv_card(y, ROOTS_H, 0);
        afv_wrapped(CARD_X, y + 32, CARD_TEXT_W, AFV_OFF, 22, 24, 1,
                    "private/extra_roots.pem cannot be read (see private/log.txt).");
    }
}

static void draw_account(const AfvJobState *s)
{
    char line[300], host[AFV_ENDPOINT_MAX], when[24];
    int signing_in = s->kind == AFV_JOB_SIGN_IN;
    afv_card(ACTION_Y, ACTION_H, 1);
    if (account_rc < 0)
        snprintf(line, sizeof(line), "The account file cannot be read");
    else if (account.signed_in)
        snprintf(line, sizeof(line), "Signed in as %s", account.user);
    else
        snprintf(line, sizeof(line), "Not signed in");
    afv_wrapped(CARD_X, ACTION_Y + 36, 700, account_rc < 0 ? AFV_OFF : AFV_WHITE, 28, 30, 1, line);
    afv_badge(BADGE_X, ACTION_Y + 10, BADGE_W, BADGE_H,
              signing_in ? "Signing in…" : account.signed_in || account_rc < 0 ? "Sign out" : "Sign in", signing_in);
    if (account_rc < 0)
        snprintf(line, sizeof(line), "Sign out removes it and its copies; then sign in again.");
    else if (account.signed_in) {
        host_of(account.endpoint, host, sizeof(host));
        snprintf(line, sizeof(line), ankiweb(account.endpoint) ? "Server: AnkiWeb (%s)" : "Server: %s", host);
    } else
        snprintf(line, sizeof(line), "Sign in to AnkiWeb or to your own Anki sync server.");
    afv_wrapped(CARD_X, ACTION_Y + 72, CARD_TEXT_W, AFV_DIM, 24, 26, 1, line);
    if (signing_in)
        stage_words(s, line, sizeof(line));
    else if (account.signed_in && account.last_sync > 0) {
        utc_words(account.last_sync, when, sizeof(when));
        snprintf(line, sizeof(line), "Last sync: %s", when);
    } else if (account.signed_in)
        snprintf(line, sizeof(line), "Not synced yet.");
    else
        snprintf(line, sizeof(line), "The password is sent once, for the server's key: it is not stored.");
    afv_wrapped(CARD_X, ACTION_Y + 108, CARD_TEXT_W, AFV_DIM, 22, 24, 1, line);
    int y = NOTE_Y; /* the notes below, one after the other */
    if (account_rc >= 0 && (!account.signed_in || ankiweb(account.endpoint))) {
        afv_card(y, NOTE_H, 0);
        afv_text(CARD_X, y + 28, AFV_WHITE, 24, "AnkiWeb");
        afv_wrapped(CARD_X, y + 54, CARD_TEXT_W, AFV_DIM, 22, 24, 2,
                    "Anki for Vita is not an approved AnkiWeb client yet: AnkiWeb may refuse it. A self-hosted "
                    "Anki sync server works.");
        y += NOTE_H + 8;
    }
    if (account_rc >= 0)
        draw_roots(y);
}

static void draw_sync(const AfvJobState *s)
{
    char line[300], when[24];
    int syncing = s->kind == AFV_JOB_SYNC;
    afv_card(ACTION_Y, ACTION_H, 1);
    afv_text(CARD_X, ACTION_Y + 36, AFV_WHITE, 28, "Sync now");
    afv_badge(BADGE_X, ACTION_Y + 10, BADGE_W, BADGE_H, syncing ? (s->cancelling ? "Stopping…" : "Syncing…") : "Sync", syncing);
    if (syncing)
        stage_words(s, line, sizeof(line));
    else if (account_rc < 0)
        snprintf(line, sizeof(line), "The account file cannot be read: see the Account page.");
    else if (!account.signed_in)
        snprintf(line, sizeof(line), "Sign in on the Account page first.");
    else if (pending < 0)
        snprintf(line, sizeof(line), "The inbox cannot be read.");
    else if (pending == 0)
        snprintf(line, sizeof(line), "No notes waiting in the inbox.");
    else
        snprintf(line, sizeof(line), "%d note%s waiting in the inbox to add.", pending, pending == 1 ? "" : "s");
    afv_wrapped(CARD_X, ACTION_Y + 72, CARD_TEXT_W, !syncing && (pending < 0 || account_rc < 0) ? AFV_OFF : AFV_DIM, 24,
                26, 1, line);
    if (syncing) {
        if (s->have_progress && s->total)
            afv_progress_bar(CARD_X, ACTION_Y + 96, CARD_TEXT_W, 14, s->done, s->total);
    } else {
        const char *last = !strcmp(last_result, "error") ? " The last try failed: see below."
                           : !strcmp(last_result, "cancelled") ? " The last try was stopped."
                           : !strcmp(last_result, "full_sync_needed") ? " The last try needs a full sync." : "";
        if (account.signed_in && account.last_sync > 0) {
            utc_words(account.last_sync, when, sizeof(when));
            snprintf(line, sizeof(line), "Last sync: %s.%s", when, last);
        } else
            snprintf(line, sizeof(line), "%s%s", account.signed_in ? "Not synced yet." : "", account.signed_in ? last : "");
        if (line[0])
            afv_wrapped(CARD_X, ACTION_Y + 108, CARD_TEXT_W, AFV_DIM, 22, 24, 1, line);
    }
    afv_card(HELP_Y, HELP_H, 0);
    afv_text(CARD_X, HELP_Y + 28, AFV_WHITE, 24, "How it works");
    afv_wrapped(CARD_X, HELP_Y + 56, CARD_TEXT_W, AFV_DIM, 22, 24, 4,
                "This Vita's copy of the collection and the server's are merged both ways, media included. Notes "
                "other apps hand in through the inbox are added first. When the two cannot be merged, the app asks "
                "which copy to keep. No cards are reviewed here.");
}

static void draw_inbox(const AfvJobState *s)
{
    char line[300];
    if (!counts_valid) {
        afv_card(ROW_Y, ACTION_H, 0);
        if (s->kind == AFV_JOB_COUNT) {
            stage_words(s, line, sizeof(line));
            afv_wrapped(CARD_X, ROW_Y + 36, CARD_TEXT_W, AFV_WHITE, 26, 28, 1, line);
        } else
            afv_wrapped(CARD_X, ROW_Y + 36, CARD_TEXT_W, AFV_WHITE, 26, 28, 1, "Press Start to count the inbox.");
        return;
    }
    if (!counts.clients) {
        afv_card(ROW_Y, ACTION_H, 0);
        afv_wrapped(CARD_X, ROW_Y + 36, CARD_TEXT_W, AFV_WHITE, 26, 28, 1, "No app has handed in notes yet.");
        afv_wrapped(CARD_X, ROW_Y + 70, CARD_TEXT_W, AFV_DIM, 22, 24, 3,
                    "Apps such as Rubi put notes in ux0:data/Anki_for_vita/inbox/. The next sync adds them to the "
                    "collection, and this page counts them and their results.");
        return;
    }
    for (int r = 0; r < ROWS && inbox_top + r < counts.clients; r++) {
        const AfvCountsClient *c = &counts.c[inbox_top + r];
        int y = ROW_Y + r * ROW_PITCH;
        size_t n;
        afv_card(y, ROW_H, inbox_top + r == inbox_selected);
        afv_wrapped(CARD_X, y + 30, 440, AFV_WHITE, 26, 28, 1, c->name);
        /* what needs the user, beside the name: notes for a newer app, results that cannot be read */
        line[0] = '\0';
        n = 0;
        if (c->unknown)
            n += (size_t)snprintf(line, sizeof(line), "%d for a newer app", c->unknown);
        if (c->unreadable && n < sizeof(line))
            snprintf(line + n, sizeof(line) - n, "%s%d unreadable", n ? ", " : "", c->unreadable);
        if (line[0])
            afv_wrapped(500, y + 30, 420, AFV_OFF, 22, 24, 1, line);
        snprintf(line, sizeof(line), "%d waiting, %d added, %d not synced yet, %d duplicate, %d rejected", c->waiting,
                 c->added, c->unsynced, c->duplicate, c->rejected);
        afv_wrapped(CARD_X, y + 58, CARD_TEXT_W, AFV_DIM, 20, 22, 1, line);
    }
}

#ifdef AFV_TEST_BUILD
/* The test build's Self-test page: the run card, then a row per check (its name, pass or fail, its
 * sentence cut to the row: the whole of it is in the log and the export). */
static void draw_selftest(const AfvJobState *s)
{
    char line[200];
    int running = s->kind == AFV_JOB_SELFTEST;
    afv_card(ACTION_Y, 80, 1);
    afv_text(CARD_X, ACTION_Y + 34, AFV_WHITE, 28, "Self-test");
    afv_badge(BADGE_X, ACTION_Y + 10, BADGE_W, BADGE_H, running ? "Checking…" : "Run", running);
    if (running)
        stage_words(s, line, sizeof(line));
    else if (!selftest.n)
        snprintf(line, sizeof(line), "The test build's checks: storage, TLS, roots, a collection, the inbox, the index, memory.");
    else
        snprintf(line, sizeof(line), "%d of %d passed. The log: ux0:data/Anki_for_vita/log.txt.", selftest.n - selftest.failed,
                 selftest.n);
    afv_wrapped(CARD_X, ACTION_Y + 64, CARD_TEXT_W, AFV_DIM, 20, 22, 1, line);
    for (int i = 0; i < selftest.n && i < AFV_SELFTEST_LINES; i++) {
        const AfvSelftestLine *l = &selftest.line[i];
        int y = ACTION_Y + 112 + i * 26;
        afv_text(CARD_X, y, l->ok ? AFV_ACCENT : AFV_OFF, 20, l->ok ? "PASS" : "FAIL");
        afv_text(CARD_X + 64, y, AFV_WHITE, 20, l->name);
        afv_wrapped(CARD_X + 230, y, CARD_TEXT_W - 230, AFV_DIM, 18, 20, 1, l->text);
    }
}
#endif

static void draw_about(void)
{
    /* AGPL-3.0's Appropriate Legal Notices (its section 0 and 5(d); audit-afv-app F6): the copyright, no
     * warranty, that it may be conveyed, where the licence is, and the source offer (N8). Each block
     * wraps to what it needs, one under the other. */
    static const struct { int lines; const char *text; } blocks[] = {
        {3, "Keeps a copy of your Anki collection on this Vita and syncs it with a sync server; it never reviews "
            "cards. Other apps hand it notes through its file interface, in ux0:data/Anki_for_vita/."},
#ifdef AFV_WITH_NET
        {2, "Copyright (C) 2026 bee-san and the Anki for Vita contributors. Anki's sync code (rslib), which it links: "
            "Copyright (C) Ankitects Pty Ltd and contributors."},
#else
        {2, "Copyright (C) 2026 bee-san and the Anki for Vita contributors. This build has no sync engine: Anki's code is "
            "not in it."},
#endif
        {2, "This program comes with ABSOLUTELY NO WARRANTY. It is free software: you may convey and modify it "
            "under the GNU AGPL-3.0-or-later."},
        {3, "The licence: LICENSE.txt in ux0:app/ANKV00001/, and gnu.org/licenses/agpl-3.0. The source: "
            "Anki_for_vita-" AFV_BUILD_VERSION "-source.tar.gz, released beside this VPK, and "
            "github.com/bee-san/Anki_for_vita."},
    };
    int y = AFV_CONTENT_Y + 66;
    afv_card(AFV_CONTENT_Y, AFV_CONTENT_END - AFV_CONTENT_Y, 0);
    afv_text(CARD_X, AFV_CONTENT_Y + 36, AFV_WHITE, 28, "Anki for Vita " AFV_BUILD_VERSION);
    for (size_t i = 0; i < sizeof(blocks) / sizeof(blocks[0]); i++) {
        afv_wrapped(CARD_X, y, CARD_TEXT_W, AFV_DIM, 18, 20, blocks[i].lines, blocks[i].text);
        y += blocks[i].lines * 20 + 8;
    }
}

/* Inbox notes of a version this app does not know, in every client listed. */
static int unknown_notes(void)
{
    int n = 0;
    for (int i = 0; i < counts.clients; i++)
        n += counts.c[i].unknown;
    return n;
}

static const char *default_status(void)
{
    switch (page) {
    case AFV_PAGE_ACCOUNT:
        return account.signed_in ? "Signed in. Sync on the Sync page." : "Sign in once: the password is exchanged for the server's key.";
    case AFV_PAGE_SYNC: return "Sync sends the inbox's notes and merges both ways.";
    case AFV_PAGE_INBOX:
        if (counts_valid && unknown_notes())
            return "Some notes are for a newer version of this app: update Anki for Vita to add them.";
        if (counts_valid && counts.more_clients)
            return "More apps have notes than this page lists.";
        return "Counted from the inbox and the outbox, as the last sync left them.";
#ifdef AFV_TEST_BUILD
    case AFV_PAGE_SELFTEST: return "A test build: it logs more, to ux0:data/Anki_for_vita/log.txt.";
#endif
    default: return "Anki for Vita " AFV_BUILD_VERSION ".";
    }
}

static void hints(const AfvJobState *s, char *out, size_t cap)
{
    if (q.id)
        snprintf(out, cap, "Left/Right: choose   %s: OK   %s: cancel", buttons.enter_glyph, buttons.cancel_glyph);
    else if (s->kind == AFV_JOB_SIGN_IN || s->kind == AFV_JOB_SYNC || s->kind == AFV_JOB_SELFTEST)
        snprintf(out, cap, "%s: stop   Select: page", buttons.cancel_glyph);
    else if (page == AFV_PAGE_ACCOUNT)
        snprintf(out, cap, "%s: %s   %sStart: refresh   Select: page   %s: exit", buttons.enter_glyph,
                 account.signed_in || account_rc < 0 ? "sign out" : "sign in",
                 roots_choice() ? "\xE2\x96\xB3: CA   " : "", buttons.cancel_glyph);
    else if (page == AFV_PAGE_SYNC)
        snprintf(out, cap, "%s: sync now   Start: refresh   Select: page   %s: exit", buttons.enter_glyph, buttons.cancel_glyph);
    else if (page == AFV_PAGE_INBOX)
        snprintf(out, cap, "Up/Down: app   Start: count again   Select: page   %s: exit", buttons.cancel_glyph);
#ifdef AFV_TEST_BUILD
    else if (page == AFV_PAGE_SELFTEST)
        snprintf(out, cap, "%s: run   \xE2\x96\xA1: export logs   Select: page   %s: exit", buttons.enter_glyph,
                 buttons.cancel_glyph);
#endif
    else
        snprintf(out, cap, "Select: page   %s: exit", buttons.cancel_glyph);
}

static void draw_screen(int dialog)
{
    AfvJobState s;
    char controls[160];
    afv_job_state(&s);
    vita2d_start_drawing();
    vita2d_clear_screen();
    afv_header(tabs, page, VERSION);
    if (dialog)
        afv_wrapped(CARD_X, AFV_CONTENT_Y + 36, CARD_TEXT_W, AFV_WHITE, 26, 28, 1, "Type it on the keyboard.");
    else if (q.id)
        draw_question();
    else if (page == AFV_PAGE_ACCOUNT)
        draw_account(&s);
    else if (page == AFV_PAGE_SYNC)
        draw_sync(&s);
    else if (page == AFV_PAGE_INBOX)
        draw_inbox(&s);
#ifdef AFV_TEST_BUILD
    else if (page == AFV_PAGE_SELFTEST)
        draw_selftest(&s);
#endif
    else
        draw_about();
    hints(&s, controls, sizeof(controls));
    afv_footer(status[0] ? status : default_status(), status[0] && status_error, dialog ? "" : controls);
    vita2d_end_drawing();
    if (dialog)
        vita2d_common_dialog_update();
    vita2d_swap_buffers();
    if (dialog)
        sceDisplayWaitVblankStart();
}

/* ---------------- the app ---------------- */

int afv_app_init(const AfvPlatform *p)
{
    int rc;
    buttons = afv_buttons_read();
    rc = afv_engine_start(p);
    afv_log("start: Anki for Vita " AFV_APP_VERSION "; engine start rc=%d", rc);
    if (vita2d_init() < 0 || afv_draw_init() < 0) {
        afv_log("start: no display or no system font");
        return -1;
    }
    vita2d_set_clear_color(AFV_BG);
    sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG);
    sceTouchSetSamplingState(SCE_TOUCH_PORT_FRONT, SCE_TOUCH_SAMPLING_STATE_START);
    memset(&stick, 0, sizeof(stick));
    memset(&q, 0, sizeof(q));
    previous = 0;
    touched = 0;
    status[0] = '\0';
    status_error = 0;
    show(AFV_PAGE_ACCOUNT);
    if (account.signed_in)
        page = AFV_PAGE_SYNC, pending = afv_counts_waiting();
    return 0;
}

#if AFV_VERBOSE
/* A job's stage, logged once each time it changes (the test build). */
static void log_stage(void)
{
    static int last_kind, last_stage = -1;
    AfvJobState s;
    afv_job_state(&s);
    if (s.kind != last_kind || (s.have_progress && s.stage != last_stage && s.kind != AFV_JOB_COUNT)) {
        if (s.kind)
            afv_log("job %d: stage %d, %llu of %llu", s.kind, s.have_progress ? s.stage : -1,
                    (unsigned long long)s.done, (unsigned long long)s.total);
        last_kind = s.kind;
        last_stage = s.have_progress ? s.stage : -1;
    }
}
#endif

int afv_app_frame(void)
{
    SceCtrlData pad;
    SceTouchData touch;
    uint32_t pressed;
    uint64_t now;
    int move, tx = -1, ty = -1, leave = 0;
    memset(&pad, 0, sizeof(pad));
    if (sceCtrlPeekBufferPositive(0, &pad, 1) < 1)
        pad.ly = AFV_STICK_CENTER; /* a failed read: no buttons, the stick at rest */
    pressed = pad.buttons & ~previous;
    previous = pad.buttons;
#if AFV_VERBOSE
    log_stage();
#endif
    now = sceKernelGetProcessTimeWide();
    move = afv_stick_scroll(&stick, pad.ly, now);
    memset(&touch, 0, sizeof(touch));
    sceTouchPeek(SCE_TOUCH_PORT_FRONT, &touch, 1);
    if (touch.reportNum && !touched) {
        tx = touch.report[0].x / 2;
        ty = touch.report[0].y / 2;
    }
    touched = touch.reportNum != 0;
    afv_job_tick(now);
    reap();
    if (q.id != Q_NONE)
        question_input(pressed, tx, ty);
    else
        leave = page_input(pressed, move, tx, ty);
    if (keyboard_ran) {
        /* the keyboard's closing press and touch are not this app's: the next sample is no new press,
         * and a stick still pushed moves nothing until it is let go (Rubi's Games search) */
        keyboard_ran = 0;
        previous = UINT32_MAX;
        touched = 1;
        afv_stick_latch(&stick);
    }
    if (leave)
        return 1;
    draw_screen(0);
    return 0;
}

void afv_app_quit(void)
{
    afv_job_quit();
    vita2d_wait_rendering_done();
    afv_draw_fini();
    afv_log("quit");
}

int afv_app_page(void) { return page; }
int afv_app_asking(void) { return q.id != Q_NONE; }
