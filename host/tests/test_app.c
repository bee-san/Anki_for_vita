/* Anki for Vita's screens (src/app/app.c) on the host, with the scripted SDK (host/tests/stubs/) and
 * the fake engine (host/tests/fake_engine.c), on a temporary memory card. The worker is a real
 * thread: a test draws frames while a gated engine call waits, presses Cancel, or leaves the app.
 *
 * Every path of the pages: the layout of each page and question; signing in to AnkiWeb and to one's
 * own server, an http:// address refused (in every build), bad
 * addresses, the keyboard cancelled at each step, a wrong password, a stop; signing out (confirmed,
 * cancelled, a removal that fails) and an unreadable account; a sync with no changes, synced,
 * stopped half way, each error, the clock, a refused key; the full-sync question (both directions,
 * download only, upload only, neither; Upload's second confirmation; Cancel); the memory block
 * refused, a thread that cannot start; the PS button lock and the block released on every path; the
 * keep-awake tick; leaving during a sign-in, a sync and a count; the Inbox page's rows, touch and
 * stick; and the log, which never holds the password, the host key, the user name or a card's words.
 *
 * Text widths are the stub's metrics (10 units an ASCII character, 18 any other, an 18-unit em), not
 * the console's PVF fonts. Each test runs in its own process (acutest's default). */
#define main acutest_main
#include "acutest.h"
#undef main
#include "test_tmpdir.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "account.h"
#include "app.h"
#include "draw.h"
#include "errors.h"
#include "fake_engine.h"
#include "job.h"
#include "paths.h"
#include "sdk.h"

#define USER "learner@example.com"
#define PASSWORD "correct horse battery staple"
#define OWN "https://anki.example.net:27701"
#define LOCK_KEYS (SCE_SHELL_UTIL_LOCK_TYPE_PS_BTN | SCE_SHELL_UTIL_LOCK_TYPE_POWEROFF_MENU)
#define CROSS SCE_CTRL_CROSS
#define CIRCLE SCE_CTRL_CIRCLE
#define ENTER_IME SCE_IME_DIALOG_BUTTON_ENTER
#define CLOSE_IME SCE_IME_DIALOG_BUTTON_CLOSE

/* ---------------- the harness ---------------- */

static char card[PATH_MAX];
static AfvPlatform platform;

static void fresh_card(void)
{
    TEST_ASSERT(afv_test_tmpdir_new(card, sizeof(card)) != NULL);
    TEST_ASSERT(chdir(card) == 0);
    TEST_ASSERT(mkdir("ux0:data", 0777) == 0 && mkdir(AFV_APP_ROOT, 0777) == 0);
    afv_test_io_reset();
    afv_test_sdk_reset();
    afv_fake_reset();
}

static void start_app(void)
{
    memset(&platform, 0, sizeof(platform));
    platform.root = AFV_APP_ROOT;
    TEST_ASSERT(afv_app_init(&platform) == 0);
    TEST_CHECK(afv_fake_started == 1 && !strcmp(afv_fake_platform.root, AFV_APP_ROOT));
}

/* A card with an account already signed in (an earlier sign-in), then the app. */
static void boot_signed_in(const char *endpoint)
{
    fresh_card();
    TEST_ASSERT(afv_fake_account(endpoint, USER, 0) == 0);
    start_app();
}

static void boot(void)
{
    fresh_card();
    start_app();
}

static int frame_rc(void)
{
    afv_test_sdk.now_us += 16667;
    return afv_app_frame();
}
static void frame(void) { TEST_ASSERT(frame_rc() == 0); }
static void press(unsigned b)
{
    afv_test_sdk.buttons = b;
    frame();
    afv_test_sdk.buttons = 0;
    frame();
}
static void tap(int x, int y)
{
    afv_test_sdk.touch = 1;
    afv_test_sdk.touch_x = x;
    afv_test_sdk.touch_y = y;
    frame();
    afv_test_sdk.touch = 0;
    frame();
}
/* Frames until the job is joined (at most 10 s). */
static void wait_idle(void)
{
    for (int i = 0; i < 10000 && afv_job_busy(); i++) {
        frame();
        if (afv_job_busy())
            usleep(1000);
    }
    TEST_ASSERT(!afv_job_busy());
    frame();
}
/* The engine call waits at its gate (at most 10 s). */
static void wait_gate(void)
{
    for (int i = 0; i < 10000 && !afv_fake_at_gate(); i++)
        usleep(1000);
    TEST_ASSERT(afv_fake_at_gate());
}
/* Nothing is held once a job has ended: the PS button, the block, the thread. */
static void nothing_held(const char *after)
{
    TEST_CHECK_(!afv_test_sdk.shell_locked && afv_test_sdk.lock_calls == afv_test_sdk.unlock_calls,
                "%s: the PS button lock %d (%d locks, %d unlocks)", after, afv_test_sdk.shell_locked,
                afv_test_sdk.lock_calls, afv_test_sdk.unlock_calls);
    TEST_CHECK_(afv_test_sdk.blocks_alive == 0 && afv_test_sdk.blocks_allocated == afv_test_sdk.blocks_freed,
                "%s: %d blocks alive", after, afv_test_sdk.blocks_alive);
    TEST_CHECK_(afv_test_sdk.threads_alive == 0 && afv_test_sdk.threads_started == afv_test_sdk.threads_joined,
                "%s: %d threads alive", after, afv_test_sdk.threads_alive);
}

/* ---------------- what the last frame drew ---------------- */

static const AfvTestText *text_with(const char *s)
{
    for (int i = 0; i < afv_test_frame.texts; i++)
        if (strstr(afv_test_frame.text[i].s, s))
            return &afv_test_frame.text[i];
    return NULL;
}
static int shown(const char *s) { return text_with(s) != NULL; }
/* The status box's rows, joined by a space (a wrapped row drops the space it was cut at). */
static const char *footer(void)
{
    static char out[1024];
    size_t n = 0;
    out[0] = '\0';
    for (int i = 0; i < afv_test_frame.texts; i++) {
        const AfvTestText *t = &afv_test_frame.text[i];
        if (t->x == 40 && t->y >= AFV_FOOTER_TEXT_Y && t->y < AFV_FOOTER_Y + AFV_FOOTER_H)
            n += (size_t)snprintf(out + n, sizeof(out) - n, "%s%s", n ? " " : "", t->s);
    }
    return out;
}
static unsigned footer_color(void)
{
    for (int i = 0; i < afv_test_frame.texts; i++)
        if (afv_test_frame.text[i].x == 40 && afv_test_frame.text[i].y == AFV_FOOTER_TEXT_Y)
            return afv_test_frame.text[i].color;
    return 0;
}
static const char *hints_row(void)
{
    for (int i = 0; i < afv_test_frame.texts; i++)
        if (afv_test_frame.text[i].y == AFV_HINTS_Y)
            return afv_test_frame.text[i].s;
    return "";
}
/* A badge's label is centred text inside a rectangle; the label drawn in the accent badge (active). */
static int stub_width(const char *s, float px)
{
    float w = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++)
        if (*p < 0x80)
            w += px * 10 / 18;
        else if ((*p & 0xC0) != 0x80)
            w += px;
    return (int)(w + 0.5f);
}
/* The rectangle a text is inside of, of this colour (a button or a badge), or NULL. */
static const AfvTestRect *box_of(const AfvTestText *t, unsigned color)
{
    for (int i = afv_test_frame.rects - 1; i >= 0; i--) {
        const AfvTestRect *r = &afv_test_frame.rect[i];
        if (r->color == color && t->x >= r->x && t->x < r->x + r->w && t->y > r->y && t->y <= r->y + r->h)
            return r;
    }
    return NULL;
}
static const AfvTestText *text_exactly(const char *s)
{
    for (int i = 0; i < afv_test_frame.texts; i++)
        if (!strcmp(afv_test_frame.text[i].s, s))
            return &afv_test_frame.text[i];
    return NULL;
}
/* The question's button with this label is the focused one (drawn on the accent). */
static int focused_button(const char *label)
{
    const AfvTestText *t = text_exactly(label);
    return t && box_of(t, AFV_ACCENT) != NULL;
}
static int button_center(const char *label, int *x, int *y)
{
    const AfvTestText *t = text_exactly(label);
    const AfvTestRect *r = t ? (box_of(t, AFV_ACCENT) ? box_of(t, AFV_ACCENT) : box_of(t, AFV_BG)) : NULL;
    if (!r)
        return 0;
    *x = r->x + r->w / 2;
    *y = r->y + r->h / 2;
    return 1;
}

static void read_file(const char *path, char *out, size_t cap)
{
    FILE *f = fopen(path, "rb");
    size_t n = 0;
    if (f) {
        n = fread(out, 1, cap - 1, f);
        fclose(f);
    }
    out[n] = '\0';
}
static int there(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0;
}
/* The log holds none of these (NULL-terminated). */
static void log_holds_none(const char *const *secrets)
{
    static char text[256 * 1024];
    read_file(AFV_APP_LOG, text, sizeof(text));
    for (int i = 0; secrets[i]; i++)
        TEST_CHECK_(!strstr(text, secrets[i]), "the log holds '%s':\n%s", secrets[i], text);
}
static int log_has(const char *s)
{
    static char text[256 * 1024];
    read_file(AFV_APP_LOG, text, sizeof(text));
    return strstr(text, s) != NULL;
}
static const char *const secrets[] = {USER, PASSWORD, AFV_FAKE_HKEY, "learner", "horse", "5f3a9c0de1b2", "27701", NULL};

/* The keyboard replies of a sign-in to AnkiWeb, then the question's AnkiWeb (focused). */
static void sign_in_to_ankiweb_with(const char *password)
{
    afv_test_ime_reply(ENTER_IME, USER, 0);
    afv_test_ime_reply(ENTER_IME, password, 0);
    press(CROSS); /* the Account page's Sign in: the question */
    TEST_ASSERT(afv_app_asking());
    press(CROSS); /* AnkiWeb */
}

/* The password's buffer and the keyboard's own were wiped. */
static void password_wiped(void)
{
    const char *p = afv_job_password();
    int zero = 1;
    for (int i = 0; i < AFV_PASSWORD_MAX; i++)
        zero &= p[i] == 0;
    TEST_CHECK_(zero, "the password buffer holds '%.*s'", AFV_PASSWORD_MAX, p);
    for (int i = 0; i < afv_test_sdk.ime_calls && i < 24; i++)
        TEST_CHECK_(afv_test_sdk.ime[i].input_wiped_at_term || afv_test_sdk.ime_terms <= i,
                    "keyboard %d: its buffer was not wiped before the dialog ended", i);
}

/* ---------------- the layout ---------------- */

/* Every text inside the screen; the pages' texts in the room between the tabs and the status box;
 * none runs into another on its line (stub metrics). */
static void layout_holds(const char *what)
{
    for (int i = 0; i < afv_test_frame.texts; i++) {
        const AfvTestText *t = &afv_test_frame.text[i];
        int w = stub_width(t->s, t->px), top = t->y - (int)(t->px * 0.8f), bottom = t->y + (int)(t->px * 0.25f);
        TEST_CHECK_(t->x >= 0 && t->x + w <= 960 && top >= 0 && bottom <= 544, "%s: '%s' at %d,%d leaves the screen",
                    what, t->s, t->x, t->y);
        if (t->y > AFV_TAB_Y + AFV_TAB_H && t->y < AFV_FOOTER_Y)
            TEST_CHECK_(top >= AFV_CONTENT_Y && bottom <= AFV_CONTENT_END && t->x >= 28 && t->x + w <= 932,
                        "%s: '%s' at %d,%d is outside the page's room", what, t->s, t->x, t->y);
        for (int k = 0; k < afv_test_frame.texts; k++) {
            const AfvTestText *u = &afv_test_frame.text[k];
            if (k != i && u->y == t->y && u->x > t->x)
                TEST_CHECK_(t->x + w <= u->x, "%s: '%s' runs into '%s'", what, t->s, u->s);
        }
    }
}

static void the_pages_and_their_layout(void)
{
    boot();
    frame();
    /* the title row and the four tabs, Account chosen */
    TEST_CHECK(shown("Anki for Vita") && shown("v" AFV_APP_VERSION) && shown("Select: page"));
    TEST_CHECK(shown("Account") && shown("Sync") && shown("Inbox") && shown("About"));
    TEST_CHECK(afv_app_page() == AFV_PAGE_ACCOUNT && !afv_app_asking());
    TEST_CHECK(shown("Not signed in") && shown("Sign in") && shown("AnkiWeb"));
    TEST_CHECK(shown("Anki for Vita is not an approved AnkiWeb client yet"));
    TEST_CHECK_(!strcmp(hints_row(), "×: sign in   Start: refresh   Select: page   ○: exit"), "%s", hints_row());
    layout_holds("Account");
    /* Select goes round the pages */
    press(SCE_CTRL_SELECT);
    TEST_CHECK(afv_app_page() == AFV_PAGE_SYNC && shown("Sync now") && shown("Sign in on the Account page first."));
    TEST_CHECK(shown("How it works"));
    layout_holds("Sync");
    press(SCE_CTRL_SELECT);
    TEST_CHECK(afv_app_page() == AFV_PAGE_INBOX);
    wait_idle(); /* its count */
    TEST_CHECK(shown("No app has handed in notes yet."));
    layout_holds("Inbox");
    press(SCE_CTRL_SELECT);
    TEST_CHECK(afv_app_page() == AFV_PAGE_ABOUT && shown("Anki for Vita " AFV_APP_VERSION));
    TEST_CHECK(shown("AGPL-3.0-or-later") && shown("github.com/bee-san/Anki_for_vita"));
    /* AGPL-3.0's notices (audit-afv-app F6): the copyright, no warranty, conveying, where the licence is,
     * and the source offer (N8: the release's source archive) */
    TEST_CHECK(shown("Copyright (C) 2026 bee-san and the Anki for Vita contributors.") && shown("ABSOLUTELY NO WARRANTY") &&
               shown("you may convey") && shown("and modify it under the GNU AGPL-3.0-or-later.") &&
               shown("LICENSE.txt in ux0:app/ANKV00001/") &&
               shown("Anki_for_vita-0.1.0-source.tar.gz"));
    layout_holds("the About page");
    TEST_CHECK(shown("code is not in it.") && !shown("(rslib), which it links")); /* (N5: no rslib without the engine) */
    TEST_CHECK(shown("never reviews cards"));
    layout_holds("About");
    press(SCE_CTRL_SELECT);
    TEST_CHECK(afv_app_page() == AFV_PAGE_ACCOUNT);
    /* a touched tab chooses its page; the gaps between tabs and outside them do nothing */
    tap(AFV_TAB_X(3) + 10, AFV_TAB_Y + 5);
    TEST_CHECK(afv_app_page() == AFV_PAGE_ABOUT);
    tap(AFV_TAB_X(1) - 4, AFV_TAB_Y + 20); /* the gap before Sync's tab */
    TEST_CHECK(afv_app_page() == AFV_PAGE_ABOUT);
    tap(AFV_TAB_X(1) + AFV_TAB_W - 1, AFV_TAB_Y + AFV_TAB_H - 1);
    TEST_CHECK(afv_app_page() == AFV_PAGE_SYNC);
    tap(AFV_TAB_X(0) + 100, AFV_TAB_Y + AFV_TAB_H); /* below the tabs: the page, not a tab */
    TEST_CHECK(afv_app_page() == AFV_PAGE_SYNC);
    /* the questions' layout */
    tap(AFV_TAB_X(0) + 100, AFV_TAB_Y + 20);
    press(CROSS);
    TEST_CHECK(afv_app_asking() && shown("Sign in to") && focused_button("AnkiWeb") && shown("My own server") &&
               shown("Cancel"));
    TEST_CHECK_(!strcmp(hints_row(), "Left/Right: choose   ×: OK   ○: cancel"), "%s", hints_row());
    layout_holds("the server question");
    /* while a question is open, Select and the tabs change nothing */
    press(SCE_CTRL_SELECT);
    tap(AFV_TAB_X(2) + 50, AFV_TAB_Y + 20);
    TEST_CHECK(afv_app_asking() && afv_app_page() == AFV_PAGE_ACCOUNT);
    press(CIRCLE);
    TEST_CHECK(!afv_app_asking() && strstr(footer(), "Sign in cancelled. Nothing was changed."));
    /* a Japanese console: ○ enters, × cancels */
    afv_app_quit();
    fresh_card();
    afv_test_sdk.button_assign = 0;
    start_app();
    frame();
    TEST_CHECK_(!strcmp(hints_row(), "○: sign in   Start: refresh   Select: page   ×: exit"), "%s", hints_row());
    afv_test_sdk.buttons = CIRCLE; /* ○ enters here: the question */
    TEST_CHECK(frame_rc() == 0 && afv_app_asking());
    afv_test_sdk.buttons = 0;
    frame();
    press(CROSS); /* × cancels it */
    TEST_CHECK(!afv_app_asking());
    afv_test_sdk.buttons = CROSS; /* and, idle, leaves */
    TEST_CHECK(frame_rc() == 1);
    afv_app_quit();
}

/* ---------------- signing in ---------------- */

static void sign_in_to_ankiweb(void)
{
    AfvFakeStep ok = {0};
    ok.save = 1;
    ok.steps = 2;
    ok.step[0].stage = AFV_SYNC_STAGE_CONNECT;
    ok.step[1].stage = AFV_SYNC_STAGE_SIGN_IN;
    ok.use = 4096;
    boot();
    afv_fake_script(&ok);
    sign_in_to_ankiweb_with(PASSWORD);
    /* the two keyboards: the user name as an address, the password masked */
    TEST_ASSERT(afv_test_sdk.ime_calls == 2);
    TEST_CHECK(afv_test_sdk.ime[0].type == SCE_IME_TYPE_MAIL && !strcmp(afv_test_sdk.ime[0].title, "AnkiWeb e-mail address"));
    TEST_CHECK(afv_test_sdk.ime[0].option == (SCE_IME_OPTION_NO_AUTO_CAPITALIZATION | SCE_IME_OPTION_NO_ASSISTANCE));
    TEST_CHECK(afv_test_sdk.ime[0].textbox == SCE_IME_DIALOG_TEXTBOX_MODE_WITH_CLEAR);
    TEST_CHECK(afv_test_sdk.ime[1].textbox == SCE_IME_DIALOG_TEXTBOX_MODE_PASSWORD && !afv_test_sdk.ime[1].initial[0]);
    TEST_CHECK(afv_test_sdk.ime[1].option & SCE_IME_OPTION_NO_ASSISTANCE);
    TEST_CHECK(afv_test_sdk.ime_module_loads == 2 && afv_test_sdk.ime_module_unloads == 2);
    /* the job: its block, its thread, the PS button */
    TEST_CHECK(afv_test_sdk.threads_created == 1 && afv_test_sdk.last_stack == AFV_JOB_STACK &&
               afv_test_sdk.last_affinity == 0 && afv_test_sdk.last_priority == 0x10000100);
    TEST_CHECK_(afv_test_sdk.last_block_size == 257 * 4096 && afv_test_sdk.last_block_type == SCE_KERNEL_MEMBLOCK_TYPE_USER_RW,
                "a block of %u B", afv_test_sdk.last_block_size);
    TEST_CHECK(afv_test_sdk.lock_calls == 1 && afv_test_sdk.power_ticks >= 1 && !afv_test_sdk.block_misaligned);
    wait_idle();
    nothing_held("a sign-in");
    /* what the engine got */
    TEST_ASSERT(afv_fake_ncalls == 1);
    TEST_CHECK(afv_fake_calls[0].kind == 1 && !strcmp(afv_fake_calls[0].endpoint, "") &&
               !strcmp(afv_fake_calls[0].user, USER) && !strcmp(afv_fake_calls[0].password, PASSWORD));
    TEST_CHECK(afv_fake_calls[0].arena_ok && afv_fake_calls[0].arena_size == 257 * 4096);
    TEST_CHECK(afv_fake_calls[0].password_at == afv_job_password());
    password_wiped();
    /* the page */
    TEST_CHECK_(strstr(footer(), "Signed in as " USER " (sync.ankiweb.net).") != NULL, "%s", footer());
    TEST_CHECK(shown("Signed in as " USER) && shown("Server: AnkiWeb (sync.ankiweb.net)") && shown("Sign out"));
    TEST_CHECK(shown("Not synced yet.") && shown("Anki for Vita is not an approved AnkiWeb client yet"));
    TEST_CHECK(there(AFV_APP_ACCOUNT));
    TEST_CHECK(log_has("sign in: server sync.ankiweb.net rc=0"));
    log_holds_none(secrets);
}

static void sign_in_to_my_own_server(void)
{
    AfvFakeStep ok = {0};
    ok.save = 1;
    boot();
    afv_fake_script(&ok);
    afv_test_ime_reply(ENTER_IME, "  " OWN "  ", 0); /* typed with spaces around it */
    afv_test_ime_reply(ENTER_IME, USER, 0);
    afv_test_ime_reply(ENTER_IME, PASSWORD, 0);
    press(CROSS);
    press(SCE_CTRL_RIGHT);
    TEST_CHECK(focused_button("My own server"));
    press(SCE_CTRL_RIGHT);
    TEST_CHECK(focused_button("Cancel"));
    press(SCE_CTRL_RIGHT); /* the last: stays */
    TEST_CHECK(focused_button("Cancel"));
    press(SCE_CTRL_LEFT);
    press(CROSS);
    TEST_CHECK(afv_test_sdk.ime_calls == 3 && afv_test_sdk.ime[0].type == SCE_IME_TYPE_URL &&
               !strcmp(afv_test_sdk.ime[0].initial, "https://") && !strcmp(afv_test_sdk.ime[1].title, "User name"));
    wait_idle();
    nothing_held("a sign-in to one's own server");
    TEST_CHECK_(!strcmp(afv_fake_calls[0].endpoint, OWN "/"), "endpoint %s", afv_fake_calls[0].endpoint);
    TEST_CHECK(shown("Server: anki.example.net") && !shown("AnkiWeb (") && !shown("not an approved AnkiWeb client"));
    TEST_CHECK(log_has("sign in: server anki.example.net rc=0"));
    /* signing out and in again: the address typed before is offered, and the server question starts on it */
    password_wiped();
    log_holds_none(secrets);
}

/* The question's fingerprint lines show the whole SHA-256 (two lines of 16 pairs). */
static int fingerprint_shown(void)
{
    char first[64];
    snprintf(first, sizeof(first), "SHA-256 %.47s", afv_fake_roots.fingerprint);
    return shown(first) && text_exactly(afv_fake_roots.fingerprint + 48) != NULL;
}

/* A sign-in to one's own server with private/extra_roots.pem there: after the address, before the
 * user name and password, the app shows the CA (subject, SHA-256) for that one host and asks;
 * "Don't trust it" is focused. Trusted: the engine gets the file's SHA-256 and the Account page says
 * the CA is in use. */
static void the_extra_roots_trusted_at_a_sign_in(void)
{
    AfvFakeStep ok = {0};
    ok.save = 1;
    boot();
    afv_fake_roots_file(1);
    afv_fake_script(&ok);
    afv_test_ime_reply(ENTER_IME, OWN, 0);
    afv_test_ime_reply(ENTER_IME, USER, 0);
    afv_test_ime_reply(ENTER_IME, PASSWORD, 0);
    press(SCE_CTRL_START); /* the page read again: the file is there now */
    TEST_CHECK(shown("private/extra_roots.pem is there: a sign-in to your server asks about it."));
    press(CROSS);
    press(SCE_CTRL_RIGHT);
    press(CROSS); /* My own server: the address */
    TEST_CHECK(afv_test_sdk.ime_calls == 1 && afv_test_sdk.threads_created == 0);
    TEST_CHECK(shown("Trust this certificate authority?") && focused_button("Don't trust it"));
    TEST_CHECK(shown("For anki.example.net only: private/extra_roots.pem"));
    TEST_CHECK(shown(afv_fake_roots.subject) && fingerprint_shown());
    TEST_CHECK(shown("Any app can write that file: trust it only if it is your server's CA."));
    layout_holds("the trust question");
    press(SCE_CTRL_LEFT);
    TEST_CHECK(focused_button("Trust it"));
    press(CROSS);
    TEST_CHECK(afv_test_sdk.ime_calls == 3 && !strcmp(afv_test_sdk.ime[1].title, "User name"));
    wait_idle();
    TEST_CHECK_(afv_fake_ncalls == 1 && !strcmp(afv_fake_calls[0].trust, afv_fake_roots.file_sha256), "trust '%s'",
                afv_fake_calls[0].trust);
    TEST_CHECK(!strcmp(afv_fake_calls[0].endpoint, OWN "/") && !strcmp(afv_fake_pin, afv_fake_roots.file_sha256));
    TEST_CHECK(shown("CA in use for anki.example.net: private/extra_roots.pem"));
    TEST_CHECK(shown(afv_fake_roots.subject) && strstr(hints_row(), "\xE2\x96\xB3: CA   Start") != NULL && strstr(hints_row(), ": exit") != NULL);
    layout_holds("the Account page, the CA in use");
    password_wiped();
    log_holds_none(secrets);
}

/* "Don't trust it" signs in with Mozilla's roots only; Cancel stops before the user name. */
static void the_extra_roots_not_trusted_or_cancelled(void)
{
    AfvFakeStep ok = {0};
    ok.save = 1;
    boot();
    afv_fake_roots_file(4);
    afv_fake_script(&ok);
    afv_test_ime_reply(ENTER_IME, OWN, 0);
    press(CROSS);
    press(SCE_CTRL_RIGHT);
    press(CROSS);
    TEST_CHECK(shown("For anki.example.net only: private/extra_roots.pem"));
    press(SCE_CTRL_RIGHT);
    TEST_CHECK(focused_button("Cancel"));
    press(CROSS);
    TEST_CHECK_(strstr(footer(), "Sign in cancelled. Nothing was changed.") != NULL, "%s", footer());
    TEST_CHECK(afv_test_sdk.ime_calls == 1 && afv_test_sdk.threads_created == 0 && afv_fake_ncalls == 0);
    /* again, and "Don't trust it" (focused) */
    afv_test_ime_reply(ENTER_IME, OWN, 0);
    afv_test_ime_reply(ENTER_IME, USER, 0);
    afv_test_ime_reply(ENTER_IME, PASSWORD, 0);
    press(CROSS);
    press(CROSS); /* (the server question starts on "My own server" now) */
    TEST_CHECK(focused_button("Don't trust it"));
    press(CROSS);
    wait_idle();
    TEST_CHECK(afv_fake_ncalls == 1 && afv_fake_calls[0].trust[0] == '\0' && !afv_fake_pin[0]);
    TEST_CHECK(shown("Not trusted for anki.example.net (\xE2\x96\xB3): private/extra_roots.pem"));
    password_wiped();
}

/* audit-afv-deep F5: a file of several certificates is never trusted (the bridge would trust every one,
 * the question can show one): the sign-in's question says why and offers no "Trust it"; the card and
 * the triangle say so too, and a pin can still be turned off. */
static void a_file_of_several_certificates_is_refused(void)
{
    AfvFakeStep ok = {0};
    ok.save = 1;
    boot();
    afv_fake_roots_file(5);
    afv_fake_roots.certs = 3;
    afv_fake_script(&ok);
    afv_test_ime_reply(ENTER_IME, OWN, 0);
    afv_test_ime_reply(ENTER_IME, USER, 0);
    afv_test_ime_reply(ENTER_IME, PASSWORD, 0);
    press(CROSS);
    press(SCE_CTRL_RIGHT);
    press(CROSS);
    TEST_CHECK(shown("This certificate file cannot be trusted") && shown("holds 3 certificates."));
    TEST_CHECK(!text_exactly("Trust it") && focused_button("Sign in without it"));
    layout_holds("the refusal of a file of several certificates");
    press(CROSS);
    wait_idle();
    TEST_CHECK(afv_fake_ncalls == 1 && afv_fake_calls[0].trust[0] == '\0' && !afv_fake_pin[0]);
    TEST_CHECK(shown("private/extra_roots.pem holds 3 certificates: only a file of one") &&
               text_with("private/extra_roots.pem holds 3")->color == AFV_OFF);
    press(SCE_CTRL_TRIANGLE);
    TEST_CHECK(shown("This certificate file cannot be trusted") && !text_exactly("Trust it") && focused_button("OK"));
    press(CROSS);
    TEST_CHECK(afv_fake_trust_calls == 0);
    /* a pin made before (an earlier file of one), now a file of two: only "Stop trusting it" */
    afv_fake_roots_file(6);
    snprintf(afv_fake_pin, sizeof(afv_fake_pin), "%s", afv_fake_roots.file_sha256);
    afv_fake_roots_file(7);
    afv_fake_roots.certs = 2;
    press(SCE_CTRL_START);
    TEST_CHECK(shown("private/extra_roots.pem changed since you trusted it and now holds 2"));
    press(SCE_CTRL_TRIANGLE);
    TEST_CHECK(shown("holds 2 certificates.") && !text_exactly("Trust it") && focused_button("Cancel"));
    press(SCE_CTRL_LEFT);
    TEST_CHECK(focused_button("Stop trusting it"));
    press(CROSS);
    TEST_CHECK(afv_fake_trust_calls == 1 && !afv_fake_trusted[0] && !afv_fake_pin[0]);
    password_wiped();
}

/* AnkiWeb never gets the pin: no question at its sign-in (nor for an address under ankiweb.net, in capitals), and
 * the Account page says the file is not used for it. */
static void no_trust_question_for_ankiweb(void)
{
    AfvFakeStep ok = {0};
    ok.save = 1;
    boot();
    afv_fake_roots_file(2);
    afv_fake_script(&ok);
    afv_fake_script(&ok);
    sign_in_to_ankiweb_with(PASSWORD);
    wait_idle();
    TEST_CHECK(afv_test_sdk.ime_calls == 2 && afv_fake_calls[0].trust[0] == '\0');
    TEST_CHECK(shown("private/extra_roots.pem is there; it is never used for AnkiWeb."));
    TEST_CHECK(strstr(hints_row(), "\xE2\x96\xB3") == NULL);
    press(SCE_CTRL_TRIANGLE);
    TEST_CHECK(!shown("Trust this certificate authority?") && !shown("Stop trusting"));
    /* signed out, then one's own server at an AnkiWeb address */
    press(CROSS);
    press(SCE_CTRL_LEFT);
    press(CROSS); /* Sign out */
    afv_test_ime_reply(ENTER_IME, "https://Sync.AnkiWeb.NET/", 0);
    afv_test_ime_reply(ENTER_IME, USER, 0);
    afv_test_ime_reply(ENTER_IME, PASSWORD, 0);
    press(CROSS);
    press(SCE_CTRL_RIGHT);
    press(CROSS);
    TEST_CHECK(!shown("Trust this certificate authority?") && afv_test_sdk.ime_calls == 5);
    wait_idle();
    TEST_CHECK(afv_fake_ncalls == 2 && afv_fake_calls[1].trust[0] == '\0' && !afv_fake_pin[0]);
    password_wiped();
}

/* Signed in to one's own server with a pin: the triangle turns it off and on; a file that changed
 * is shown (its new subject and SHA-256) and refused for a sync until trusted again or turned off; a
 * trust the engine refuses changes nothing; a file that is gone can only be turned off. */
static void the_pin_on_the_account_page(void)
{
    AfvFakeStep ok = {0};
    char sha2[65];
    fresh_card();
    TEST_ASSERT(afv_fake_account(OWN "/", USER, 0) == 0);
    afv_fake_roots_file(1);
    snprintf(afv_fake_pin, sizeof(afv_fake_pin), "%s", afv_fake_roots.file_sha256);
    start_app();
    press(SCE_CTRL_SELECT);
    press(SCE_CTRL_SELECT);
    press(SCE_CTRL_SELECT); /* (a signed-in app opens on the Sync page) the Account page */
    TEST_CHECK(shown("CA in use for anki.example.net: private/extra_roots.pem") && fingerprint_shown());
    /* off */
    press(SCE_CTRL_TRIANGLE);
    TEST_CHECK(shown("Stop trusting the certificate?") && focused_button("Cancel"));
    press(CROSS);
    TEST_CHECK(afv_fake_trust_calls == 0 && strstr(footer(), "Nothing was changed.") != NULL);
    press(SCE_CTRL_TRIANGLE);
    press(SCE_CTRL_LEFT);
    press(CROSS);
    TEST_CHECK(afv_fake_trust_calls == 1 && !afv_fake_trusted[0] && !afv_fake_pin[0]);
    TEST_CHECK_(strstr(footer(), "no longer trusted") != NULL, "%s", footer());
    TEST_CHECK(shown("Not trusted for anki.example.net (\xE2\x96\xB3): private/extra_roots.pem"));
    /* on again, the file as it is */
    press(SCE_CTRL_TRIANGLE);
    TEST_CHECK(shown("Trust this certificate authority?") && fingerprint_shown() && focused_button("Cancel"));
    press(SCE_CTRL_LEFT);
    press(CROSS);
    TEST_CHECK(afv_fake_trust_calls == 2 && !strcmp(afv_fake_pin, afv_fake_roots.file_sha256));
    TEST_CHECK_(strstr(footer(), "is trusted for anki.example.net.") != NULL, "%s", footer());
    /* the file changes: shown, a sync refused before it starts */
    afv_fake_roots_file(2);
    snprintf(sha2, sizeof(sha2), "%s", afv_fake_roots.file_sha256);
    press(SCE_CTRL_START);
    TEST_CHECK(shown("private/extra_roots.pem changed since you trusted it") && shown("CN=Home Sync CA 2"));
    TEST_CHECK(text_with("private/extra_roots.pem changed") && text_with("private/extra_roots.pem changed")->color == AFV_OFF);
    layout_holds("the Account page, a changed file");
    press(SCE_CTRL_SELECT);
    {
        int threads = afv_test_sdk.threads_created, blocks = afv_test_sdk.blocks_allocated;
        press(CROSS);
        TEST_CHECK_(strstr(footer(), "has changed since you trusted it") != NULL, "%s", footer());
        TEST_CHECK(afv_fake_ncalls == 0 && afv_test_sdk.threads_created == threads && afv_test_sdk.blocks_allocated == blocks);
    }
    press(SCE_CTRL_SELECT);
    press(SCE_CTRL_SELECT);
    press(SCE_CTRL_SELECT); /* back on the Account page */
    /* trusted again: but the file changed once more meanwhile (the engine refuses: nothing changes) */
    press(SCE_CTRL_TRIANGLE);
    TEST_CHECK(shown("The certificate file has changed: trust it?") && focused_button("Cancel"));
    afv_fake_trust_rc = AFV_E_TLS;
    press(SCE_CTRL_LEFT);
    press(SCE_CTRL_LEFT);
    TEST_CHECK(focused_button("Trust it"));
    press(CROSS);
    TEST_CHECK(!strcmp(afv_fake_trusted, sha2) && strcmp(afv_fake_pin, sha2) != 0); /* the pin as it was */
    TEST_CHECK_(strstr(footer(), "changed again (or is gone): nothing was changed") != NULL, "%s", footer());
    afv_fake_trust_rc = 0;
    press(SCE_CTRL_TRIANGLE);
    press(SCE_CTRL_LEFT);
    press(SCE_CTRL_LEFT);
    press(CROSS);
    TEST_CHECK(!strcmp(afv_fake_pin, sha2) && shown("CA in use for anki.example.net"));
    /* the file gone: only "Stop trusting it" */
    memset(&afv_fake_roots, 0, sizeof(afv_fake_roots));
    press(SCE_CTRL_START);
    TEST_CHECK(shown("private/extra_roots.pem is gone since you trusted it"));
    press(SCE_CTRL_TRIANGLE);
    TEST_CHECK(shown("The certificate file is gone") && !text_exactly("Trust it") && focused_button("Cancel"));
    press(SCE_CTRL_LEFT);
    press(CROSS);
    TEST_CHECK(!afv_fake_pin[0] && !shown("is gone since") && !shown("CA in use"));
    TEST_CHECK(strstr(hints_row(), "\xE2\x96\xB3") == NULL);
    (void)ok;
    TEST_CHECK(log_has("account: extra roots trusted rc=0") && log_has("account: extra roots no longer trusted rc=0"));
    log_holds_none(secrets);
}

/* A file the engine cannot read: the page says so, and a sign-in to one's own server asks nothing. */
static void an_unreadable_extra_roots_file(void)
{
    AfvFakeStep ok = {0};
    ok.save = 1;
    boot();
    afv_fake_roots_rc = AFV_E_SYNC_LOCAL;
    press(SCE_CTRL_START);
    TEST_CHECK(shown("private/extra_roots.pem cannot be read (see private/log.txt)."));
    TEST_CHECK(log_has("account: the extra-roots file cannot be read: rc="));
    afv_fake_script(&ok);
    afv_test_ime_reply(ENTER_IME, OWN, 0);
    afv_test_ime_reply(ENTER_IME, USER, 0);
    afv_test_ime_reply(ENTER_IME, PASSWORD, 0);
    press(CROSS);
    press(SCE_CTRL_RIGHT);
    press(CROSS);
    wait_idle();
    TEST_CHECK(afv_test_sdk.ime_calls == 3 && afv_fake_ncalls == 1 && afv_fake_calls[0].trust[0] == '\0');
    password_wiped();
}

/* audit-afv-deep F1: while a sync is inside the engine, page changes, Start and a touch on a tab make
 * no engine call (the pages keep the account and the extra-roots file as last read); the job's end
 * reads them again. */
static void no_engine_call_while_a_sync_runs(void)
{
    AfvFakeStep gated = {0};
    int reads;
    fresh_card();
    TEST_ASSERT(afv_fake_account(OWN "/", USER, 0) == 0);
    afv_fake_roots_file(1);
    snprintf(afv_fake_pin, sizeof(afv_fake_pin), "%s", afv_fake_roots.file_sha256);
    start_app();
    gated.gate = 1;
    gated.save = 1;
    afv_fake_script(&gated);
    press(CROSS); /* Sync now, on the Sync page */
    wait_gate();
    reads = afv_fake_roots_reads;
    for (int i = 0; i < 8; i++)
        press(SCE_CTRL_SELECT); /* every page twice */
    press(SCE_CTRL_SELECT);
    press(SCE_CTRL_SELECT);
    press(SCE_CTRL_SELECT); /* the Account page */
    press(SCE_CTRL_START);
    press(SCE_CTRL_TRIANGLE); /* (refused while busy) */
    tap(120, 76); /* the Account tab */
    TEST_CHECK_(afv_fake_overlaps == 0, "%d engine calls during the sync", afv_fake_overlaps);
    TEST_CHECK(afv_fake_roots_reads == reads && afv_fake_trust_calls == 0);
    TEST_CHECK(shown("Signed in as " USER) && shown("CA in use for anki.example.net"));
    afv_fake_open();
    wait_idle();
    TEST_CHECK(afv_fake_overlaps == 0 && afv_fake_roots_reads > reads); /* read again once it ended */
    nothing_held("a sync with page changes");
}

/* audit-afv-app B2: the two threads' file work overlapped. While the sync is held open, the worker
 * reads the account through vita_fs in a loop (as the engine's stages read files) and the test presses
 * Start and changes pages 1,000 times: the page calls nothing of the engine, and none of the worker's
 * reads fails. After the reap the pages read the account again. */
static void the_worker_s_file_work_and_the_pages_overlap(void)
{
    AfvFakeStep gated = {0};
    fresh_card();
    TEST_ASSERT(afv_fake_account(OWN "/", USER, 0) == 0);
    afv_fake_roots_file(1);
    snprintf(afv_fake_pin, sizeof(afv_fake_pin), "%s", afv_fake_roots.file_sha256);
    start_app();
    gated.gate = 1;
    gated.save = 1;
    afv_fake_script(&gated);
    afv_fake_busy_reads = 1;
    press(CROSS);
    wait_gate();
    for (int i = 0; i < 1000; i++)
        press(i % 3 ? SCE_CTRL_START : SCE_CTRL_SELECT);
    afv_fake_busy_reads = 0;
    TEST_CHECK_(afv_fake_reads > 100 && afv_fake_read_fails == 0, "%d of %d reads failed", afv_fake_read_fails,
                afv_fake_reads);
    TEST_CHECK_(afv_fake_overlaps == 0, "%d engine calls from the page during the sync", afv_fake_overlaps);
    afv_fake_open();
    wait_idle();
    TEST_CHECK(afv_fake_overlaps == 0 && afv_fake_ncalls == 1);
    nothing_held("a sync with its file work and the pages overlapped");
}

static int all_zero(const char *p, size_t n)
{
    for (size_t i = 0; i < n; i++)
        if (p[i])
            return 0;
    return 1;
}

/* audit-afv-app N2: a sign-in or a sync asked for while a job runs is refused before it touches the
 * running job's inputs (its mode, its server); the password given is wiped. */
static void a_job_asked_for_while_one_runs(void)
{
    AfvFakeStep gated = {0};
    char msg[160];
    boot_signed_in("");
    gated.gate = 1;
    afv_fake_script(&gated);
    TEST_ASSERT(afv_job_sync(AFV_SYNC_NORMAL, msg, sizeof(msg)) == 0);
    wait_gate();
    TEST_CHECK(afv_job_sync(AFV_SYNC_FULL_UPLOAD, msg, sizeof(msg)) < 0 && strstr(msg, "Wait for the sync to end first."));
    snprintf(afv_job_password(), AFV_PASSWORD_MAX, "%s", PASSWORD);
    TEST_CHECK(afv_job_sign_in(OWN "/", USER, NULL, msg, sizeof(msg)) < 0 && strstr(msg, "Wait for the sync"));
    TEST_CHECK(all_zero(afv_job_password(), AFV_PASSWORD_MAX));
    afv_fake_open();
    wait_idle();
    TEST_CHECK_(afv_fake_ncalls == 1 && afv_fake_calls[0].kind == 2 && afv_fake_calls[0].mode == AFV_SYNC_NORMAL,
                "%d calls, mode %d", afv_fake_ncalls, afv_fake_calls[0].mode);
    nothing_held("a job asked for while one runs");
}

/* audit-afv-deep F6, M14a: the worker wipes the password as soon as the engine returns, before the
 * job is reaped (no frame runs here, so nothing reaps it). */
static void the_password_is_wiped_when_the_engine_returns(void)
{
    AfvFakeStep ok = {0};
    AfvJobResult r;
    char msg[160];
    int wiped = 0;
    boot();
    afv_fake_script(&ok);
    snprintf(afv_job_password(), AFV_PASSWORD_MAX, "%s", PASSWORD);
    TEST_ASSERT(afv_job_sign_in("", USER, NULL, msg, sizeof(msg)) == 0);
    for (int i = 0; i < 5000 && !wiped; i++) {
        wiped = all_zero(afv_job_password(), AFV_PASSWORD_MAX);
        if (!wiped)
            usleep(1000);
    }
    TEST_CHECK_(wiped, "the password is still in the buffer, the job not reaped");
    TEST_CHECK(afv_fake_ncalls == 1 && !strcmp(afv_fake_calls[0].password, PASSWORD));
    for (int i = 0; i < 5000 && !afv_job_reap(&r); i++)
        usleep(1000);
    TEST_CHECK(r.kind == AFV_JOB_SIGN_IN);
}

/* M14b: the reap wipes the password buffer whatever the job, so that nothing typed outlives a job. */
static void the_reap_wipes_a_leftover_password(void)
{
    AfvFakeStep ok = {0};
    AfvJobResult r;
    char msg[160];
    int reaped = 0;
    boot_signed_in("");
    afv_fake_script(&ok);
    TEST_ASSERT(afv_job_sync(AFV_SYNC_NORMAL, msg, sizeof(msg)) == 0);
    snprintf(afv_job_password(), AFV_PASSWORD_MAX, "%s", PASSWORD); /* left in the buffer during the job */
    for (int i = 0; i < 5000 && !(reaped = afv_job_reap(&r)); i++)
        usleep(1000);
    TEST_ASSERT(reaped && r.kind == AFV_JOB_SYNC);
    TEST_CHECK(all_zero(afv_job_password(), AFV_PASSWORD_MAX));
}

#ifdef AFV_TEST_BUILD
/* ---------------- the owner's test build (src/app/flavour.h) ---------------- */

static void to_selftest_page(void)
{
    for (int i = 0; i < 8 && afv_app_page() != AFV_PAGE_SELFTEST; i++)
        press(SCE_CTRL_SELECT);
    TEST_ASSERT(afv_app_page() == AFV_PAGE_SELFTEST);
}

/* Its version says it is a test build (the header and About), five tabs fit, and it logs to ROOT/log.txt. */
static void the_test_build_s_version(void)
{
    boot();
    frame();
    TEST_CHECK(shown("v0.1.0-test.1") && shown("Self-test"));
    layout_holds("the test build's Account page");
    for (int i = 0; i < 3; i++)
        press(SCE_CTRL_SELECT);
    TEST_CHECK(afv_app_page() == AFV_PAGE_ABOUT && shown("Anki for Vita 0.1.0-test.1"));
    TEST_CHECK(shown("Anki_for_vita-0.1.0-test.1-source.tar.gz"));
    layout_holds("the test build's About page");
    TEST_CHECK(there(AFV_APP_ROOT "/log.txt") && !there(AFV_APP_PRIVATE "/log.txt"));
    /* a sign-in's verbose lines: the steps by name, never what was typed */
    {
        AfvFakeStep ok = {0};
        ok.save = 1;
        afv_fake_script(&ok);
        press(SCE_CTRL_SELECT);
        press(SCE_CTRL_SELECT);
        afv_test_ime_reply(ENTER_IME, OWN, 0);
        afv_test_ime_reply(ENTER_IME, USER, 0);
        afv_test_ime_reply(ENTER_IME, PASSWORD, 0);
        press(CROSS);
        press(SCE_CTRL_RIGHT);
        press(CROSS);
        wait_idle();
        TEST_CHECK(log_has("question 1: asked") && log_has("question 1: answer 2") && log_has("keyboard: Password") &&
                   log_has("job 1: stage"));
        log_holds_none(secrets);
    }
}

/* The Self-test page: Enter runs every check on the worker (the engine's with the job's block, TLS to
 * sync.ankiweb.net), each line PASS or FAIL, each logged; the engine is not called from the page
 * meanwhile (F1); the PS lock, the block and the thread are released after. */
static void the_self_test_page(void)
{
    boot_signed_in(OWN "/");
    to_selftest_page();
    TEST_CHECK(shown("The test build's checks") && strstr(hints_row(), ": export logs") != NULL);
    layout_holds("the Self-test page");
    press(CROSS);
    wait_idle();
    TEST_CHECK_(afv_fake_selftest_calls == 5 && !strcmp(afv_fake_selftest_host, "sync.ankiweb.net"), "%d calls, host '%s'",
                afv_fake_selftest_calls, afv_fake_selftest_host);
    TEST_CHECK(afv_fake_overlaps == 0);
    TEST_CHECK(shown("Storage") && shown("TLS") && shown("Roots") && shown("Collection") && shown("Inbox dry run") &&
               shown("Index dry run") && shown("Memory"));
    TEST_CHECK(text_exactly("FAIL") == NULL && text_exactly("PASS") != NULL);
    TEST_CHECK_(strstr(footer(), "Self-test: 7 of 7 passed.") != NULL, "%s", footer());
    TEST_CHECK(shown("Free: 204800 KB main, 102400 KB CDRAM, 20480 KB phycont."));
    TEST_CHECK(log_has("self-test: PASS Storage: ux0:data/Anki_for_vita/ and private/ can be written") &&
               log_has("self-test: 7 of 7 passed"));
    TEST_CHECK(!there(AFV_APP_ROOT "/selftest.probe") && !there(AFV_APP_PRIVATE "/selftest.probe"));
    TEST_CHECK(log_has("page: Self-test") && log_has("job 4: stage")); /* the verbose log */
    layout_holds("the Self-test page's lines");
    nothing_held("a self-test");
    log_holds_none(secrets);
}

/* A check that fails (the engine's TLS; storage with a file where inbox/ goes; the memory query) says
 * FAIL in the error colour; Cancel stops a run between checks. */
static void a_self_test_that_fails_and_one_stopped(void)
{
    const AfvTestText *t;
    FILE *f;
    boot();
    TEST_ASSERT((f = fopen(AFV_APP_INBOX, "wb")) != NULL);
    fclose(f);
    afv_fake_selftest_rc[0] = AFV_E_TLS;
    afv_test_sdk.free_rc = (int)0x80020001;
    to_selftest_page();
    press(CROSS);
    wait_idle();
    TEST_CHECK_(strstr(footer(), "Self-test: 4 of 7 passed.") != NULL, "%s", footer());
    TEST_CHECK(footer_color() == AFV_OFF);
    TEST_CHECK((t = text_exactly("FAIL")) != NULL && t->color == AFV_OFF);
    TEST_CHECK(shown("Something that is not a folder is in the place of inbox/.") && shown("fake check 0: it failed.") &&
               shown("sceKernelGetFreeMemorySize failed (0x80020001)."));
    TEST_CHECK(log_has("self-test: FAIL TLS: fake check 0: it failed."));
    /* stopped: a gated engine is not needed: Cancel before the worker's next check */
    afv_fake_selftest_rc[0] = 0;
    afv_test_sdk.free_rc = 0;
    press(CROSS);
    press(CIRCLE);
    wait_idle();
    TEST_CHECK_(strstr(footer(), "Self-test stopped after") != NULL || strstr(footer(), "Self-test: ") != NULL, "%s",
                footer());
    nothing_held("a stopped self-test");
}

/* Export logs (the square): the log, status.json, the outbox's counts and the last self-test into
 * ROOT/export/, again over an earlier export; nothing secret in any of them. */
static void export_logs(void)
{
    char text[8192];
    FILE *f;
    boot_signed_in(OWN "/");
    mkdir(AFV_APP_OUTBOX, 0777);
    mkdir(AFV_APP_OUTBOX "/rubi", 0777);
    TEST_ASSERT((f = fopen(AFV_APP_OUTBOX "/rubi/n1.json", "wb")) != NULL);
    fputs("{\"v\":1,\"status\":\"rejected\",\"synced\":false}", f);
    fclose(f);
    TEST_ASSERT((f = fopen(AFV_APP_ROOT "/status.json", "wb")) != NULL);
    fputs("{\"v\":1,\"signed_in\":true,\"server\":\"anki.example.net\",\"last_sync\":0,\"last_result\":\"none\",\"pending\":0,\"unknown\":0}", f);
    fclose(f);
    to_selftest_page();
    press(SCE_CTRL_SQUARE); /* before any self-test */
    TEST_CHECK_(strstr(footer(), "Exported to ux0:data/Anki_for_vita/export/") != NULL, "%s", footer());
    read_file(AFV_APP_EXPORT "/selftest.txt", text, sizeof(text));
    TEST_CHECK(strstr(text, "no self-test run in this session") != NULL);
    press(CROSS);
    wait_idle();
    press(SCE_CTRL_SQUARE);
    read_file(AFV_APP_EXPORT "/selftest.txt", text, sizeof(text));
    TEST_CHECK(strstr(text, "PASS Storage: ") != NULL && strstr(text, "PASS Memory: ") != NULL);
    read_file(AFV_APP_EXPORT "/outbox.txt", text, sizeof(text));
    TEST_CHECK_(strstr(text, "rubi: 0 waiting, 0 added, 0 not synced yet, 0 duplicate, 1 rejected") != NULL, "%s", text);
    read_file(AFV_APP_EXPORT "/status.json", text, sizeof(text));
    TEST_CHECK(strstr(text, "\"last_result\":\"none\"") != NULL);
    read_file(AFV_APP_EXPORT "/log.txt", text, sizeof(text));
    TEST_CHECK(strstr(text, "self-test: 7 of 7 passed") != NULL);
    for (const char *const *w = secrets; *w; w++) {
        static const char *const files[] = {AFV_APP_EXPORT "/log.txt", AFV_APP_EXPORT "/outbox.txt",
                                            AFV_APP_EXPORT "/selftest.txt", AFV_APP_EXPORT "/status.json"};
        for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
            read_file(files[i], text, sizeof(text));
            TEST_CHECK_(strstr(text, *w) == NULL, "%s holds '%s'", files[i], *w);
        }
    }
    /* during a job, the square exports nothing */
    afv_test_io_reset();
}
#endif

/* http:// is refused in every build (the engine's endpoint grammar is https:// only), in any letter case. */
static void an_http_address_is_refused(void)
{
    static const char *const http[] = {"http://192.168.1.5:8080", "HTTP://anki.example.net/"};
    boot();
    for (unsigned i = 0; i < sizeof(http) / sizeof(http[0]); i++) {
        afv_test_ime_reply(ENTER_IME, http[i], 0);
        press(CROSS);
        if (!focused_button("My own server"))
            press(SCE_CTRL_RIGHT);
        press(CROSS);
        TEST_CHECK_(strstr(footer(), "Only https:// addresses") != NULL, "%s", footer());
    }
    TEST_CHECK(footer_color() == AFV_OFF && afv_test_sdk.ime_calls == 2 && afv_test_sdk.threads_created == 0 &&
               afv_test_sdk.blocks_allocated == 0 && afv_fake_ncalls == 0);
    nothing_held("http://");
}

static void other_bad_addresses(void)
{
    static const char *const bad[] = {"ftp://anki.example.net/", "anki.example.net", "https://", "https:///x",
                                      "https://a b.example/", "https://\xc3\xa4.example/",
                                      /* audit-afv-app F1's probes: userinfo, \\, %, a port not a number */
                                      "https://alice:s3cret@anki.example.net/", "https://evil.example\\@sync.ankiweb.net/",
                                      "https://sync.ankiweb.net\\@evil.example/", "https://sync.ankiweb%2Enet/",
                                      "https://anki.example.net\\users\\alice", "https://anki.example.net:notaport/",
                                      "https://anki.example.net:0/", "https://anki.example.net:65536/",
                                      "https://anki.example.net:123456/", "https://anki.example.net/?x=1",
                                      "https://anki.example.net/#top", "https://.example.net/", "https://a..b/",
                                      "https://-a.example/", "https://a.example-/", "https://[2001:db8::g]/", "https://[]/",
                                      "https://anki.example.net/a b", "https://anki_x.example/",
                                      "https://anki.example.net./"};
    boot();
    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        afv_test_ime_reply(ENTER_IME, bad[i], 0);
        press(CROSS);
        if (!focused_button("My own server")) /* (after the first, the question starts on it) */
            press(SCE_CTRL_RIGHT);
        press(CROSS);
        TEST_CHECK_(footer_color() == AFV_OFF && (strstr(footer(), "Type the server's address as https://") ||
                                                 strstr(footer(), "no spaces") || strstr(footer(), "user name or password (@)")),
                    "'%s': %s", bad[i], footer());
        TEST_CHECK_(afv_fake_ncalls == 0 && !there(AFV_APP_ACCOUNT), "'%s' was taken", bad[i]);
    }
    TEST_CHECK(afv_test_sdk.ime_calls == (int)(sizeof(bad) / sizeof(bad[0])) && afv_test_sdk.threads_created == 0);
    nothing_held("bad addresses");
}

/* The grammar's good addresses: the scheme and the host written in lower case (N4), the port kept, a
 * path of the safe set kept with a "/" added, an IPv6 literal; the page and the log name the host. */
static void good_addresses_are_written_one_way(void)
{
    static const struct { const char *typed, *stored, *host; } good[] = {
        {"HTTPS://Anki.Example.NET:27701/sync-prefix", "https://anki.example.net:27701/sync-prefix/", "anki.example.net"},
        {"Https://[2001:DB8::1]:8080/", "https://[2001:db8::1]:8080/", "[2001:db8::1]"},
        {"https://192.168.1.10", "https://192.168.1.10/", "192.168.1.10"},
        {"https://a-b.example/x_y/z~1/", "https://a-b.example/x_y/z~1/", "a-b.example"},
    };
    boot();
    for (unsigned i = 0; i < sizeof(good) / sizeof(good[0]); i++) {
        AfvFakeStep ok = {0};
        char line[160];
        ok.save = 1;
        afv_fake_script(&ok);
        afv_test_ime_reply(ENTER_IME, good[i].typed, 0);
        afv_test_ime_reply(ENTER_IME, USER, 0);
        afv_test_ime_reply(ENTER_IME, PASSWORD, 0);
        press(CROSS);
        if (!focused_button("My own server"))
            press(SCE_CTRL_RIGHT);
        press(CROSS);
        wait_idle();
        TEST_CHECK_(!strcmp(afv_fake_calls[i].endpoint, good[i].stored), "'%s' -> '%s'", good[i].typed,
                    afv_fake_calls[i].endpoint);
        snprintf(line, sizeof(line), "Server: %s", good[i].host);
        TEST_CHECK_(shown(line), "%s", line);
        snprintf(line, sizeof(line), "sign in: server %s rc=0", good[i].host);
        TEST_CHECK_(log_has(line), "%s", line);
        press(CROSS);
        press(SCE_CTRL_LEFT);
        press(CROSS); /* sign out for the next */
    }
    nothing_held("good addresses");
}

static void the_keyboard_cancelled_at_each_step(void)
{
    boot();
    /* the address */
    afv_test_ime_reply(CLOSE_IME, NULL, 0);
    press(CROSS);
    press(SCE_CTRL_RIGHT);
    press(CROSS);
    TEST_CHECK(strstr(footer(), "Sign in cancelled. Nothing was changed.") && afv_test_sdk.ime_calls == 1);
    /* the user name */
    afv_test_ime_reply(CLOSE_IME, NULL, 0);
    press(CROSS);
    press(CROSS); /* AnkiWeb */
    TEST_CHECK(strstr(footer(), "Sign in cancelled.") && afv_test_sdk.ime_calls == 2);
    /* the password */
    afv_test_ime_reply(ENTER_IME, USER, 0);
    afv_test_ime_reply(CLOSE_IME, NULL, 0);
    press(CROSS);
    press(CROSS);
    TEST_CHECK(strstr(footer(), "Sign in cancelled.") && afv_test_sdk.ime_calls == 4);
    /* the user name typed before is offered again */
    /* empty answers; the user name typed before is offered again */
    afv_test_ime_reply(ENTER_IME, "   ", 0);
    press(CROSS);
    press(CROSS);
    TEST_CHECK_(strstr(footer(), "Type a user name.") != NULL, "%s", footer());
    TEST_CHECK(!afv_test_sdk.ime[1].initial[0] && !strcmp(afv_test_sdk.ime[4].initial, USER));
    afv_test_ime_reply(ENTER_IME, USER, 0);
    afv_test_ime_reply(ENTER_IME, "", 0);
    press(CROSS);
    press(CROSS);
    TEST_CHECK_(strstr(footer(), "Type the password.") != NULL, "%s", footer());
    /* an answer longer than its room (100 kana are 300 bytes; a user name has 127) */
    {
        char kana[400] = "";
        for (int i = 0; i < 100; i++)
            strcat(kana, "\xe3\x81\x82");
        afv_test_ime_reply(ENTER_IME, kana, 0);
        press(CROSS);
        press(CROSS);
        TEST_CHECK_(strstr(footer(), "That user name is too long. Nothing was changed.") != NULL, "%s", footer());
    }
    /* the keyboard cannot open */
    afv_test_ime_reply(ENTER_IME, USER, (int)0x80020001u);
    press(CROSS);
    press(CROSS);
    TEST_CHECK_(strstr(footer(), "Could not open the keyboard (0x80020001).") != NULL, "%s", footer());
    /* the question's own Cancel, by touch */
    press(CROSS);
    {
        int x, y;
        TEST_ASSERT(button_center("Cancel", &x, &y));
        tap(x, y);
    }
    TEST_CHECK(!afv_app_asking() && strstr(footer(), "Sign in cancelled."));
    TEST_CHECK(afv_test_sdk.threads_created == 0 && afv_fake_ncalls == 0 && !there(AFV_APP_ACCOUNT));
    password_wiped();
    nothing_held("cancelled keyboards");
}

static void a_wrong_password(void)
{
    AfvFakeStep no = {0};
    no.rc = AFV_E_SYNC_AUTH;
    no.message = "The server did not accept the user name or password.";
    boot();
    afv_fake_script(&no);
    sign_in_to_ankiweb_with("wrong password");
    wait_idle();
    nothing_held("a wrong password");
    TEST_CHECK_(strstr(footer(), "The server did not accept the user name or password.") && footer_color() == AFV_OFF,
                "%s", footer());
    TEST_CHECK(shown("Not signed in") && !there(AFV_APP_ACCOUNT));
    TEST_CHECK(log_has("sign in: server sync.ankiweb.net rc=-124"));
    password_wiped();
    {
        static const char *const more[] = {"wrong password", USER, NULL};
        log_holds_none(more);
    }
}

static void a_sign_in_stopped(void)
{
    AfvFakeStep gated = {0};
    gated.gate = 1;
    gated.steps = 1;
    gated.step[0].stage = AFV_SYNC_STAGE_CONNECT;
    boot();
    afv_fake_script(&gated);
    sign_in_to_ankiweb_with(PASSWORD);
    wait_gate();
    frame();
    TEST_CHECK(shown("Signing in…") && shown("Connecting…"));
    TEST_CHECK_(!strcmp(hints_row(), "○: stop   Select: page"), "%s", hints_row());
    TEST_CHECK(afv_test_sdk.shell_locked == LOCK_KEYS && afv_test_sdk.blocks_alive == 1);
    /* Enter does nothing while it runs; Cancel stops it */
    press(CROSS);
    TEST_CHECK(!afv_app_asking() && afv_test_sdk.threads_created == 1);
    press(CIRCLE);
    wait_idle();
    nothing_held("a stopped sign-in");
    TEST_CHECK(afv_fake_calls[0].stopped && strstr(footer(), "Stopped.") && !there(AFV_APP_ACCOUNT));
    password_wiped();
}

static void no_memory_and_no_thread(void)
{
    AfvFakeStep ok = {0};
    boot();
    afv_test_sdk.block_refuse = 1;
    sign_in_to_ankiweb_with(PASSWORD);
    TEST_CHECK_(strstr(footer(), "Not enough memory to sync: it needs 1.0 MB. Nothing was changed.") != NULL, "%s", footer());
    TEST_CHECK(afv_test_sdk.threads_created == 0 && afv_test_sdk.lock_calls == 0 && afv_fake_ncalls == 0);
    password_wiped();
    afv_test_sdk.block_refuse = 0;
    afv_test_sdk.thread_fail_create = 1;
    sign_in_to_ankiweb_with(PASSWORD);
    TEST_CHECK_(strstr(footer(), "Could not start (0x80020001). Nothing was changed.") != NULL, "%s", footer());
    nothing_held("a thread that does not start");
    password_wiped();
    afv_test_sdk.thread_fail_create = 0;
    afv_test_sdk.thread_fail_start = 1;
    sign_in_to_ankiweb_with(PASSWORD);
    TEST_CHECK(strstr(footer(), "Could not start (0x80020001)."));
    nothing_held("a thread that does not run");
    password_wiped();
    /* and for a sync */
    afv_test_sdk.thread_fail_start = 0;
    afv_app_quit();
    boot_signed_in("");
    afv_fake_script(&ok);
    afv_test_sdk.block_refuse = 1;
    TEST_CHECK(afv_app_page() == AFV_PAGE_SYNC); /* signed in: the app opens on the Sync page */
    press(CROSS);
    TEST_CHECK(strstr(footer(), "Not enough memory to sync") && afv_fake_ncalls == 0);
    nothing_held("a sync with no memory");
}

/* ---------------- signing out ---------------- */

static void sign_out_confirmed_cancelled_and_failed(void)
{
    FILE *f;
    boot_signed_in(OWN "/");
    TEST_ASSERT((f = fopen(AFV_APP_COLLECTION, "wb")) != NULL);
    fputs("SQLite format 3", f);
    fclose(f);
    press(SCE_CTRL_SELECT);
    press(SCE_CTRL_SELECT);
    press(SCE_CTRL_SELECT); /* Sync -> Inbox -> About -> Account */
    TEST_CHECK(afv_app_page() == AFV_PAGE_ACCOUNT && shown("Signed in as " USER));
    press(CROSS);
    TEST_CHECK(afv_app_asking() && shown("Sign out?") && focused_button("Cancel") && shown("Its copy of the"));
    press(CROSS); /* Cancel, focused */
    TEST_CHECK(!afv_app_asking() && strstr(footer(), "Still signed in.") && there(AFV_APP_ACCOUNT));
    press(CROSS);
    press(CIRCLE);
    TEST_CHECK(!afv_app_asking() && there(AFV_APP_ACCOUNT));
    /* a removal that fails: said, and Sign out again works */
    afv_test_io.watch = "account";
    afv_test_io.fail_remove = "account.json";
    press(CROSS);
    press(SCE_CTRL_LEFT);
    press(CROSS);
    TEST_CHECK_(strstr(footer(), "Could not remove every file of the account") && footer_color() == AFV_OFF, "%s", footer());
    TEST_CHECK(there(AFV_APP_ACCOUNT) && log_has("sign out: rc=-129"));
    afv_test_io.fail_remove = NULL;
    press(CROSS);
    press(SCE_CTRL_LEFT);
    press(CROSS);
    TEST_CHECK_(strstr(footer(), "Signed out. This Vita's copy of the collection stays.") != NULL, "%s", footer());
    TEST_CHECK(!there(AFV_APP_ACCOUNT) && there(AFV_APP_COLLECTION) && shown("Not signed in"));
    nothing_held("sign out");
    log_holds_none(secrets);
}

static void an_unreadable_account_file(void)
{
    FILE *f;
    fresh_card();
    mkdir(AFV_APP_PRIVATE, 0777);
    TEST_ASSERT((f = fopen(AFV_APP_ACCOUNT, "wb")) != NULL);
    fputs("{\"v\":1,\"hkey\":", f);
    fclose(f);
    start_app();
    frame();
    TEST_CHECK(afv_app_page() == AFV_PAGE_ACCOUNT && shown("The account file cannot be read") && shown("Sign out"));
    press(SCE_CTRL_SELECT);
    TEST_CHECK(shown("The account file cannot be read: see the Account page."));
    press(CROSS); /* Sync now: refused */
    TEST_CHECK(strstr(footer(), "sign out on the Account page") && afv_test_sdk.threads_created == 0);
    press(SCE_CTRL_SELECT);
    wait_idle();
    press(SCE_CTRL_SELECT);
    press(SCE_CTRL_SELECT);
    press(CROSS);
    TEST_CHECK(afv_app_asking() && shown("The account file cannot be read. Signing out removes it"));
    press(SCE_CTRL_LEFT);
    press(CROSS);
    TEST_CHECK(!there(AFV_APP_ACCOUNT) && shown("Not signed in"));
}

/* ---------------- syncing ---------------- */

static void start_sync_on_the_page(void)
{
    if (afv_app_page() != AFV_PAGE_SYNC)
        tap(AFV_TAB_X(1) + 50, AFV_TAB_Y + 20);
    press(CROSS);
}

static void a_sync_with_no_changes_and_one_synced(void)
{
    AfvFakeStep none = {0}, synced = {0};
    char path[PATH_MAX];
    none.outcome = AFV_SYNC_NO_CHANGES;
    none.save = 1;
    synced.outcome = AFV_SYNC_SYNCED;
    synced.message = "Synced with the server.";
    synced.added = 3, synced.present = 1, synced.duplicate = 1, synced.done = 4, synced.media_up = 5;
    synced.notes = 1234, synced.index_keys = 1200, synced.save = 1;
    synced.steps = 3;
    synced.step[0].stage = AFV_SYNC_STAGE_INBOX, synced.step[0].done = 5, synced.step[0].total = 5;
    synced.step[1].stage = AFV_SYNC_STAGE_DOWNLOAD, synced.step[1].done = 812 * 1024, synced.step[1].total = 812 * 1024;
    synced.step[2].stage = AFV_SYNC_STAGE_MEDIA, synced.step[2].done = 5, synced.step[2].total = 5;
    boot_signed_in("");
    /* two notes waiting in the inbox */
    mkdir(AFV_APP_ROOT "/inbox", 0777);
    mkdir(AFV_APP_INBOX "/rubi", 0777);
    for (int i = 0; i < 2; i++) {
        FILE *f;
        snprintf(path, sizeof(path), AFV_APP_INBOX "/rubi/n%d.json", i);
        TEST_ASSERT((f = fopen(path, "wb")) != NULL);
        fputs("{\"v\":1,\"fields\":{\"Expression\":\"\xe7\x8c\xab\"},\"media\":[\"cat_word.jpg\"]}", f);
        fclose(f);
    }
    press(SCE_CTRL_START); /* refresh */
    TEST_CHECK(afv_app_page() == AFV_PAGE_SYNC && shown("2 notes waiting in the inbox to add.") && shown("Not synced yet."));
    afv_fake_script(&none);
    afv_fake_script(&synced);
    start_sync_on_the_page();
    wait_idle();
    nothing_held("a sync with no changes");
    TEST_CHECK_(strstr(footer(), "Already in step: nothing to sync.") && footer_color() == AFV_WHITE, "%s", footer());
    TEST_CHECK_(shown("Last sync: 2026-10-19 08:53.") && afv_fake_calls[0].kind == 2 && afv_fake_calls[0].mode == AFV_SYNC_NORMAL,
                "%s", text_with("Last sync") ? text_with("Last sync")->s : "(none)");
    start_sync_on_the_page();
    wait_idle();
    nothing_held("a sync");
    TEST_CHECK_(strstr(footer(), "Synced with the server. Inbox: 3 added, 1 already there, 1 duplicate, 0 rejected.") != NULL,
                "%s", footer());
    TEST_CHECK(log_has("sync: mode=normal rc=0 outcome=1 added=3 present=1 duplicate=1 rejected=0 done=4 pending=0, "
                       "812 KB down, 0 KB up, 5 media up, 0 media down, 1234 notes, index keys 1200, arena peak"));
    {
        static const char *const words[] = {USER, AFV_FAKE_HKEY, "\xe7\x8c\xab", "cat_word", "n0.json", NULL};
        log_holds_none(words);
    }
}

static void a_sync_stopped_half_way(void)
{
    AfvFakeStep gated = {0};
    const AfvTestRect *bar = NULL;
    gated.gate = 1;
    gated.steps = 2;
    gated.step[0].stage = AFV_SYNC_STAGE_CHECK;
    gated.step[1].stage = AFV_SYNC_STAGE_DOWNLOAD, gated.step[1].done = 1258291, gated.step[1].total = 5 * 1048576;
    boot_signed_in("");
    afv_fake_script(&gated);
    start_sync_on_the_page();
    wait_gate();
    frame();
    TEST_CHECK_(shown("Downloading the collection… 1.2 MB of 5.0 MB") && shown("Syncing…"), "%s",
                text_with("Downloading") ? text_with("Downloading")->s : "(none)");
    for (int i = 0; i < afv_test_frame.rects; i++)
        if (afv_test_frame.rect[i].color == AFV_ACCENT && afv_test_frame.rect[i].h == 14)
            bar = &afv_test_frame.rect[i];
    TEST_CHECK(bar && bar->w == 870 * 1258291 / (5 * 1048576));
    TEST_CHECK(afv_test_sdk.shell_locked == LOCK_KEYS);
    /* the keep-awake tick: every 10 s */
    {
        int ticks = afv_test_sdk.power_ticks;
        afv_test_sdk.now_us += 9 * 1000000u;
        frame();
        TEST_CHECK(afv_test_sdk.power_ticks == ticks);
        afv_test_sdk.now_us += 1000000u;
        frame();
        TEST_CHECK(afv_test_sdk.power_ticks == ticks + 1);
        afv_test_sdk.now_us += 10 * 1000000u;
        frame();
        TEST_CHECK(afv_test_sdk.power_ticks == ticks + 2);
    }
    /* the pages can change meanwhile; Cancel stops it from any page, it does not leave */
    press(SCE_CTRL_SELECT);
    press(SCE_CTRL_SELECT);
    press(SCE_CTRL_SELECT);
    TEST_CHECK(afv_app_page() == AFV_PAGE_ACCOUNT);
    afv_test_sdk.buttons = CIRCLE;
    TEST_CHECK(frame_rc() == 0);
    afv_test_sdk.buttons = 0;
    wait_idle();
    nothing_held("a stopped sync");
    TEST_CHECK(afv_fake_calls[0].stopped);
    TEST_CHECK_(strstr(footer(), "Stopped. Nothing was lost: the next sync goes on from here.") != NULL, "%s", footer());
    tap(AFV_TAB_X(1) + 50, AFV_TAB_Y + 20);
    TEST_CHECK(shown("The last try was stopped."));
}

static void every_error_is_said(void)
{
    static const struct { int rc; const char *message, *want; } cases[] = {
        {AFV_E_NET, NULL, "Cannot reach the server: check the Wi-Fi"},
        {AFV_E_NET, "No Wi-Fi: turn it on in the Settings app.", "No Wi-Fi: turn it on in the Settings app."},
        {AFV_E_TLS, "The certificate of anki.example.net is not trusted: unknown authority.", "is not trusted: unknown authority."},
        {AFV_E_HTTP, NULL, "The server's reply could not be understood."},
        {AFV_E_SYNC_SERVER, "Server says: maintenance until 10:00 UTC.", "Server says: maintenance until 10:00 UTC."},
        {AFV_E_SYNC_STATE, NULL, "the next sync is a full one."},
        {AFV_E_SYNC_TOO_LARGE, "The collection is over 300 MB.", "The collection is over 300 MB."},
        {AFV_E_SYNC_LOCAL, NULL, "is the memory card full?"},
        {AFV_E_OOM, NULL, "Not enough memory."},
        {AFV_E_NO_ENGINE, NULL, "This build has no sync engine yet."},
        {AFV_E_BUSY, NULL, "Another sync or sign-in is running: try again when it ends."},
        {-999, NULL, "It failed (see private/log.txt)."},
    };
    boot_signed_in("");
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        AfvFakeStep s = {0};
        s.rc = cases[i].rc;
        s.message = cases[i].message;
        afv_fake_script(&s);
        start_sync_on_the_page();
        wait_idle();
        TEST_CHECK_(strstr(footer(), cases[i].want) && footer_color() == AFV_OFF, "rc %d: %s", cases[i].rc, footer());
        TEST_CHECK(shown("The last try failed: see below.") || shown("Not synced yet. The last try failed"));
        nothing_held("an error");
        if (afv_fake_ncalls == AFV_FAKE_STEPS) {
            afv_fake_reset();
        }
    }
}

static void a_clock_error_names_the_settings(void)
{
    AfvFakeStep clock = {0};
    clock.rc = AFV_E_SYNC_CLOCK;
    clock.message = "This Vita's clock is 6 minutes off the server's.";
    boot_signed_in("");
    afv_test_sdk.utc = 1792400000; /* 2026-10-19 08:53:20 UTC */
    afv_test_sdk.local_offset_s = 9 * 3600;
    afv_fake_script(&clock);
    start_sync_on_the_page();
    wait_idle();
    TEST_CHECK_(strstr(footer(), "This Vita's clock is 6 minutes off the server's. Check the date and time in the Settings "
                                 "app (Date & Time): this Vita's clock says 2026-10-19 17:53.") != NULL, "%s", footer());
    nothing_held("a clock error");
}

static void a_refused_key_asks_to_sign_in_again(void)
{
    AfvFakeStep refused = {0}, ok = {0};
    refused.rc = AFV_E_SYNC_AUTH;
    refused.message = "The server did not accept this Vita's key.";
    ok.save = 1;
    boot_signed_in("");
    afv_fake_script(&refused);
    afv_fake_script(&ok);
    start_sync_on_the_page();
    wait_idle();
    nothing_held("a refused key");
    TEST_CHECK(afv_app_asking() && shown("Sign in again") && focused_button("Sign in"));
    TEST_CHECK(!there(AFV_APP_ACCOUNT)); /* the refused key is gone, as AnkiDroid does */
    TEST_CHECK(log_has("sync: the key was refused; sign out rc=0"));
    afv_test_ime_reply(ENTER_IME, USER, 0);
    afv_test_ime_reply(ENTER_IME, PASSWORD, 0);
    press(CROSS); /* Sign in: the server question */
    TEST_CHECK(afv_app_asking() && shown("Sign in to") && focused_button("AnkiWeb"));
    press(CROSS);
    wait_idle();
    TEST_CHECK(there(AFV_APP_ACCOUNT) && strstr(footer(), "Signed in as " USER));
    nothing_held("signing in again");
    password_wiped();
}

/* ---------------- the full-sync question ---------------- */

static AfvFakeStep full(int up, int down)
{
    AfvFakeStep s = {0};
    s.outcome = AFV_SYNC_FULL_REQUIRED;
    s.upload_ok = up;
    s.download_ok = down;
    return s;
}

static void the_full_sync_question_both_ways(void)
{
    AfvFakeStep q = full(1, 1), done = {0};
    done.outcome = AFV_SYNC_SYNCED;
    done.message = "Downloaded the server's collection.";
    boot_signed_in(OWN "/");
    afv_fake_script(&q);
    afv_fake_script(&done);
    start_sync_on_the_page();
    wait_idle();
    nothing_held("the full-sync question");
    TEST_CHECK(afv_app_asking() && shown("Select the collection to keep") && shown("The collections cannot be combined."));
    TEST_CHECK(focused_button("Download from the server") && shown("Upload from this Vita") && shown("Cancel"));
    layout_holds("the full-sync question");
    press(CROSS); /* Download, focused */
    wait_idle();
    TEST_CHECK(afv_fake_ncalls == 2 && afv_fake_calls[1].mode == AFV_SYNC_FULL_DOWNLOAD);
    TEST_CHECK(!afv_app_asking() && strstr(footer(), "Downloaded the server's collection."));
    nothing_held("a full download");
    /* again: Upload asks a second time, its Cancel first */
    afv_fake_reset();
    q = full(1, 1);
    afv_fake_script(&q);
    start_sync_on_the_page();
    wait_idle();
    press(SCE_CTRL_RIGHT);
    TEST_CHECK(focused_button("Upload from this Vita"));
    press(CROSS);
    TEST_CHECK(afv_app_asking() && shown("Replace collection") && shown("Replace the collection on anki.example.net"));
    TEST_CHECK(focused_button("Cancel") && shown("Replace"));
    press(CROSS); /* Cancel */
    TEST_CHECK(!afv_app_asking() && strstr(footer(), "Nothing was changed. The next sync asks again.") && afv_fake_ncalls == 1);
    /* and once more, with Replace */
    q = full(1, 1);
    done.message = "Uploaded this Vita's collection.";
    afv_fake_script(&q);
    afv_fake_script(&done);
    start_sync_on_the_page();
    wait_idle();
    press(SCE_CTRL_RIGHT);
    press(CROSS);
    press(SCE_CTRL_LEFT);
    TEST_CHECK(focused_button("Replace"));
    press(CROSS);
    wait_idle();
    TEST_CHECK(afv_fake_ncalls == 3 && afv_fake_calls[2].mode == AFV_SYNC_FULL_UPLOAD);
    TEST_CHECK(strstr(footer(), "Uploaded this Vita's collection."));
    nothing_held("a full upload");
}

static void the_full_sync_question_one_way_or_none(void)
{
    AfvFakeStep q;
    int x, y;
    boot_signed_in("");
    /* download only */
    q = full(0, 1);
    afv_fake_script(&q);
    start_sync_on_the_page();
    wait_idle();
    TEST_CHECK(afv_app_asking() && focused_button("Download from the server") && !shown("Upload from this Vita"));
    TEST_CHECK(!shown("Upload from this Vita replaces"));
    press(CIRCLE); /* ○: Cancel */
    TEST_CHECK(!afv_app_asking() && strstr(footer(), "Nothing was changed.") && afv_fake_ncalls == 1);
    /* upload only: Upload focused, and it still asks again */
    q = full(1, 0);
    afv_fake_script(&q);
    start_sync_on_the_page();
    wait_idle();
    TEST_CHECK(afv_app_asking() && focused_button("Upload from this Vita") && !shown("Download from the server"));
    TEST_ASSERT(button_center("Upload from this Vita", &x, &y));
    tap(x, y);
    TEST_CHECK(afv_app_asking() && shown("Replace collection"));
    TEST_ASSERT(button_center("Cancel", &x, &y));
    tap(x, y);
    TEST_CHECK(!afv_app_asking() && afv_fake_ncalls == 2);
    /* neither way: said, no question */
    q = full(0, 0);
    q.message = "The server's collection is newer and this Vita's is empty.";
    afv_fake_script(&q);
    start_sync_on_the_page();
    wait_idle();
    TEST_CHECK(!afv_app_asking() && strstr(footer(), "The server's collection is newer"));
    TEST_CHECK(shown("The last try needs a full sync."));
    nothing_held("one way or none");
}

/* ---------------- leaving ---------------- */

static void leaving_during_a_sync_a_sign_in_and_a_count(void)
{
    AfvFakeStep gated = {0};
    gated.gate = 1;
    /* a sync */
    boot_signed_in("");
    afv_fake_script(&gated);
    start_sync_on_the_page();
    wait_gate();
    TEST_CHECK(afv_test_sdk.shell_locked == LOCK_KEYS && afv_test_sdk.blocks_alive == 1);
    afv_app_quit();
    nothing_held("leaving during a sync");
    TEST_CHECK(afv_fake_calls[0].stopped && afv_test_sdk.fonts_freed == 1);
    TEST_CHECK(log_has("job: the app closed during a sync: stopped and joined"));
    /* a sign-in */
    boot();
    afv_fake_script(&gated);
    sign_in_to_ankiweb_with(PASSWORD);
    wait_gate();
    afv_app_quit();
    nothing_held("leaving during a sign-in");
    TEST_CHECK(afv_fake_calls[0].stopped && !there(AFV_APP_ACCOUNT));
    password_wiped();
    TEST_CHECK(log_has("during a sign-in"));
    /* a count: Cancel leaves (it is not a sync), and quitting joins it */
    boot();
    for (int i = 0; i < 200; i++) {
        char path[PATH_MAX];
        FILE *f;
        snprintf(path, sizeof(path), AFV_APP_ROOT "/inbox/c%d", i % 3);
        mkdir(AFV_APP_ROOT "/inbox", 0777);
        mkdir(path, 0777);
        snprintf(path, sizeof(path), AFV_APP_ROOT "/inbox/c%d/n%d.json", i % 3, i);
        if ((f = fopen(path, "wb")))
            fclose(f);
    }
    tap(AFV_TAB_X(2) + 50, AFV_TAB_Y + 20);
    afv_test_sdk.buttons = CIRCLE;
    TEST_CHECK(frame_rc() == 1);
    afv_app_quit();
    nothing_held("leaving during a count");
    /* idle: Cancel leaves */
    boot();
    afv_test_sdk.buttons = CIRCLE;
    TEST_CHECK(frame_rc() == 1);
    afv_app_quit();
    nothing_held("leaving");
}

/* ---------------- the Inbox page ---------------- */

static void put_result(const char *client, const char *id, const char *status, int synced)
{
    char path[PATH_MAX];
    FILE *f;
    snprintf(path, sizeof(path), AFV_APP_OUTBOX "/%s", client);
    mkdir(AFV_APP_OUTBOX, 0777);
    mkdir(path, 0777);
    snprintf(path, sizeof(path), AFV_APP_OUTBOX "/%s/%s.json", client, id);
    TEST_ASSERT((f = fopen(path, "wb")) != NULL);
    fprintf(f, "{\"v\":1,\"id\":\"%s\",\"status\":\"%s\",\"synced\":%s}", id, status, synced ? "true" : "false");
    fclose(f);
}

/* The row whose card is focused: its client's name, or "". */
static const char *focused_row(void)
{
    for (int i = 0; i < afv_test_frame.texts; i++) {
        const AfvTestText *t = &afv_test_frame.text[i];
        const AfvTestRect *card = NULL;
        if (t->x != 42 || t->px != 26)
            continue;
        for (int k = 0; k < afv_test_frame.rects; k++) {
            const AfvTestRect *r = &afv_test_frame.rect[k];
            if (r->x == 24 && r->w == 912 && t->y > r->y && t->y < r->y + r->h)
                card = r;
        }
        if (card && card->color == AFV_SELECTED)
            return t->s;
    }
    return "";
}

static void the_inbox_rows_touch_and_stick(void)
{
    static const char *const names[] = {"alpha", "bravo", "charlie", "delta", "echo", "rubi"};
    fresh_card();
    for (unsigned i = 0; i < 6; i++)
        put_result(names[i], "x", i == 5 ? "duplicate" : "added", 1);
    put_result("rubi", "y", "rejected", 0);
    put_result("rubi", "z", "added", 0);
    start_app();
    tap(AFV_TAB_X(2) + 50, AFV_TAB_Y + 20);
    wait_idle();
    TEST_CHECK(shown("alpha") && shown("delta") && !shown("echo")); /* four rows */
    TEST_CHECK(!strcmp(focused_row(), "alpha"));
    TEST_CHECK(shown("0 waiting, 1 added, 0 not synced yet, 0 duplicate, 0 rejected"));
    layout_holds("the Inbox page");
    press(SCE_CTRL_DOWN);
    press(SCE_CTRL_DOWN);
    press(SCE_CTRL_DOWN);
    press(SCE_CTRL_DOWN);
    TEST_CHECK(!strcmp(focused_row(), "echo") && shown("echo") && !shown("alpha")); /* scrolled by one */
    press(SCE_CTRL_DOWN);
    TEST_CHECK(!strcmp(focused_row(), "rubi"));
    TEST_CHECK(shown("0 waiting, 0 added, 1 not synced yet, 1 duplicate, 1 rejected"));
    press(SCE_CTRL_DOWN); /* Down wraps round */
    TEST_CHECK(!strcmp(focused_row(), "alpha") && shown("alpha"));
    press(SCE_CTRL_UP);   /* and Up */
    TEST_CHECK(!strcmp(focused_row(), "rubi"));
    /* the stick: a row a push, stopping at the ends */
    afv_test_sdk.ly = 255;
    for (int i = 0; i < 40; i++)
        frame();
    afv_test_sdk.ly = 128;
    frame();
    TEST_CHECK(!strcmp(focused_row(), "rubi"));
    afv_test_sdk.ly = 0;
    for (int i = 0; i < 60; i++)
        frame();
    afv_test_sdk.ly = 128;
    frame();
    TEST_CHECK(!strcmp(focused_row(), "alpha"));
    afv_test_sdk.ly = 255;
    frame();
    afv_test_sdk.ly = 128;
    frame();
    TEST_CHECK(!strcmp(focused_row(), "bravo"));
    /* a touch on a row selects it; between rows nothing */
    tap(480, AFV_CONTENT_Y + 2 * 74 + 10);
    TEST_CHECK(!strcmp(focused_row(), "charlie"));
    tap(480, AFV_CONTENT_Y + 74 - 3);
    TEST_CHECK(!strcmp(focused_row(), "charlie"));
    /* Start counts again; a stick still pushed through a page change moves nothing on the new page */
    put_result("alpha", "w", "rejected", 0);
    press(SCE_CTRL_START);
    wait_idle();
    TEST_CHECK(shown("0 waiting, 1 added, 0 not synced yet, 0 duplicate, 1 rejected"));
    /* a note for a newer version of the interface: counted, and the page says to update the app */
    {
        FILE *f;
        mkdir(AFV_APP_INBOX, 0777);
        mkdir(AFV_APP_INBOX "/alpha", 0777);
        TEST_ASSERT((f = fopen(AFV_APP_INBOX "/alpha/next.json", "wb")) != NULL);
        fputs("{\"v\":2,\"id\":\"next\"}", f);
        fclose(f);
    }
    press(SCE_CTRL_START);
    wait_idle();
    TEST_CHECK(shown("0 waiting, 1 added, 0 not synced yet, 0 duplicate, 1 rejected") && shown("1 for a newer app"));
    TEST_CHECK_(strstr(footer(), "Some notes are for a newer version of this app: update Anki for Vita to add them.") != NULL,
                "%s", footer());
}

/* ---------------- the log ---------------- */

static void the_log_holds_no_secret(void)
{
    AfvFakeStep ok = {0}, synced = {0};
    ok.save = 1;
    synced.outcome = AFV_SYNC_SYNCED;
    synced.save = 1;
    synced.message = "Synced.";
    boot();
    afv_fake_script(&ok);
    afv_fake_script(&synced);
    afv_test_ime_reply(ENTER_IME, OWN "/private/path", 0);
    afv_test_ime_reply(ENTER_IME, USER, 0);
    afv_test_ime_reply(ENTER_IME, PASSWORD, 0);
    press(CROSS);
    press(SCE_CTRL_RIGHT);
    press(CROSS);
    wait_idle();
    tap(AFV_TAB_X(1) + 50, AFV_TAB_Y + 20);
    press(CROSS);
    wait_idle();
    press(SCE_CTRL_LEFT);
    tap(AFV_TAB_X(0) + 50, AFV_TAB_Y + 20);
    press(CROSS);
    press(SCE_CTRL_LEFT);
    press(CROSS); /* signed out */
    afv_app_quit();
    TEST_CHECK(log_has("sign in: server anki.example.net rc=0") && log_has("sync: mode=normal rc=0") &&
               log_has("sign out: rc=0") && log_has("quit"));
    {
        static const char *const more[] = {USER, PASSWORD, AFV_FAKE_HKEY, "private/path", "27701", "learner", NULL};
        log_holds_none(more);
    }
    /* nothing of the account outside the private folder, and none of it left after Sign out */
    TEST_CHECK(!there(AFV_APP_ACCOUNT) && !there(AFV_APP_ACCOUNT ".tmp") && !there(AFV_APP_ACCOUNT ".old"));
}

TEST_LIST = {
    {"the_pages_and_their_layout", the_pages_and_their_layout},
    {"sign_in_to_ankiweb", sign_in_to_ankiweb},
    {"sign_in_to_my_own_server", sign_in_to_my_own_server},
    {"an_http_address_is_refused", an_http_address_is_refused},
    {"the_extra_roots_trusted_at_a_sign_in", the_extra_roots_trusted_at_a_sign_in},
    {"the_extra_roots_not_trusted_or_cancelled", the_extra_roots_not_trusted_or_cancelled},
    {"no_trust_question_for_ankiweb", no_trust_question_for_ankiweb},
    {"a_file_of_several_certificates_is_refused", a_file_of_several_certificates_is_refused},
    {"the_pin_on_the_account_page", the_pin_on_the_account_page},
    {"an_unreadable_extra_roots_file", an_unreadable_extra_roots_file},
    {"no_engine_call_while_a_sync_runs", no_engine_call_while_a_sync_runs},
    {"the_worker_s_file_work_and_the_pages_overlap", the_worker_s_file_work_and_the_pages_overlap},
    {"the_password_is_wiped_when_the_engine_returns", the_password_is_wiped_when_the_engine_returns},
    {"the_reap_wipes_a_leftover_password", the_reap_wipes_a_leftover_password},
    {"a_job_asked_for_while_one_runs", a_job_asked_for_while_one_runs},
#ifdef AFV_TEST_BUILD
    {"the_test_build_s_version", the_test_build_s_version},
    {"the_self_test_page", the_self_test_page},
    {"a_self_test_that_fails_and_one_stopped", a_self_test_that_fails_and_one_stopped},
    {"export_logs", export_logs},
#endif
    {"other_bad_addresses", other_bad_addresses},
    {"good_addresses_are_written_one_way", good_addresses_are_written_one_way},
    {"the_keyboard_cancelled_at_each_step", the_keyboard_cancelled_at_each_step},
    {"a_wrong_password", a_wrong_password},
    {"a_sign_in_stopped", a_sign_in_stopped},
    {"no_memory_and_no_thread", no_memory_and_no_thread},
    {"sign_out_confirmed_cancelled_and_failed", sign_out_confirmed_cancelled_and_failed},
    {"an_unreadable_account_file", an_unreadable_account_file},
    {"a_sync_with_no_changes_and_one_synced", a_sync_with_no_changes_and_one_synced},
    {"a_sync_stopped_half_way", a_sync_stopped_half_way},
    {"every_error_is_said", every_error_is_said},
    {"a_clock_error_names_the_settings", a_clock_error_names_the_settings},
    {"a_refused_key_asks_to_sign_in_again", a_refused_key_asks_to_sign_in_again},
    {"the_full_sync_question_both_ways", the_full_sync_question_both_ways},
    {"the_full_sync_question_one_way_or_none", the_full_sync_question_one_way_or_none},
    {"leaving_during_a_sync_a_sign_in_and_a_count", leaving_during_a_sync_a_sign_in_and_a_count},
    {"the_inbox_rows_touch_and_stick", the_inbox_rows_touch_and_stick},
    {"the_log_holds_no_secret", the_log_holds_no_secret},
    {NULL, NULL},
};

int main(int argc, char **argv)
{
    if (!afv_test_tmpdir("app"))
        return 2;
    return acutest_main(argc, argv);
}
