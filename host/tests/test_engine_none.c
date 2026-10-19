/* The Vita build's engine stand-in (src/app/engine_none.c): no network; the account is the app's
 * file (read, signed out); a sign-in and a sync say this build cannot; no interface.json written. */
#define main acutest_main
#include "acutest.h"
#undef main
#include "test_tmpdir.h"
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "account.h"
#include "vita_fs.h"
#include "engine.h"
#include "paths.h"
#include "sdk.h"

static char card[PATH_MAX];
static int logged;
static void log_line(void *ud, const char *line)
{
    (void)ud;
    logged += !strcmp(line, "no sync engine in this build");
}

static void it_cannot_sync_and_says_so(void)
{
    AfvPlatform p;
    AfvSyncAccount a;
    AfvSyncResult r;
    AfvSyncStats st;
    AfvArena arena;
    unsigned char mem[64];
    char msg[AFV_MESSAGE_MAX];
    struct stat sb;
    TEST_ASSERT(afv_test_tmpdir_new(card, sizeof(card)) != NULL && chdir(card) == 0);
    TEST_ASSERT(mkdir("ux0:data", 0777) == 0 && mkdir(AFV_APP_ROOT, 0777) == 0);
    afv_test_io_reset();
    afv_test_sdk_reset();
    static AfvFs fs;
    afv_vita_fs(&fs); /* (the Vita's files over the scripted card, as src/app/main.c gives them) */
    memset(&p, 0, sizeof(p));
    p.root = AFV_APP_ROOT;
    p.fs = &fs;
    p.log = log_line;
    TEST_CHECK(afv_engine_start(&p) == 0 && logged == 1);
    TEST_CHECK(stat(AFV_APP_ROOT "/interface.json", &sb) != 0);
    afv_arena_init(&arena, mem, sizeof(mem));
    TEST_CHECK(afv_sync_sign_in(&arena, "", "user", "pass", NULL, msg, sizeof(msg)) == AFV_E_NO_ENGINE);
    TEST_CHECK(strstr(msg, "no sync engine yet") != NULL);
    /* the extra-roots pin: nothing offered (even with the file there), nothing trusted */
    {
        AfvExtraRoots er;
        FILE *f;
        TEST_ASSERT(mkdir(AFV_APP_ROOT "/private", 0777) == 0 && (f = fopen(AFV_APP_EXTRA_ROOTS, "wb")) != NULL);
        fputs("-----BEGIN CERTIFICATE-----\nMIIB\n-----END CERTIFICATE-----\n", f);
        fclose(f);
        memset(&er, 0x55, sizeof(er));
        TEST_CHECK(afv_sync_extra_roots_info(&arena, &er) == 0 && !er.present && !er.subject[0]);
        msg[0] = '\0';
        TEST_CHECK(afv_sync_sign_in_trusting(&arena, "https://h.example/", "user", "pass", "00", NULL, msg, sizeof(msg)) ==
                   AFV_E_NO_ENGINE);
        TEST_CHECK(strstr(msg, "no sync engine yet") != NULL);
        TEST_CHECK(afv_sync_trust(&arena, NULL) == AFV_E_NO_ENGINE);
        TEST_CHECK(afv_sync_account_load(&a) == 0 && !a.extra_roots && !a.extra_roots_changed);
    }
    TEST_CHECK(afv_sync_run(&arena, AFV_SYNC_NORMAL, NULL, &r) == AFV_E_NO_ENGINE && r.rc == AFV_E_NO_ENGINE && r.index_keys == -1 &&
               strstr(r.message, "cannot sync"));
    TEST_CHECK(afv_sync_arena_bytes() == 4096);
    afv_sync_stats(&st);
    TEST_CHECK(st.arena_peak == 0 && st.arena_total == 0 && st.bridge_heap_peak == 0);
    /* the account: none, then one an engine build wrote (src/core/account.c), then signed out; an
     * unreadable one says so and signs out too */
    TEST_CHECK(afv_sync_account_load(&a) == 0 && !a.signed_in);
    {
        AfvAccount acc;
        FILE *f;
        memset(&acc, 0, sizeof(acc));
        snprintf(acc.endpoint, sizeof(acc.endpoint), "https://anki.example.net/");
        snprintf(acc.user, sizeof(acc.user), "learner");
        snprintf(acc.hkey, sizeof(acc.hkey), "0123456789abcdef");
        TEST_ASSERT(afv_account_write(&fs, AFV_APP_ROOT, &acc) == 0);
        TEST_CHECK(afv_sync_account_load(&a) == 0 && a.signed_in && !strcmp(a.user, "learner") &&
                   !strcmp(a.endpoint, "https://anki.example.net/") && a.last_sync == 0 && !a.extra_roots);
        TEST_CHECK(afv_sync_sign_out() == 0 && afv_sync_account_load(&a) == 0 && !a.signed_in);
        TEST_ASSERT((f = fopen(AFV_APP_ROOT "/private/account.json", "wb")) != NULL);
        fputs("{\"v\":1,\"endpoint\":", f);
        fclose(f);
        TEST_CHECK(afv_sync_account_load(&a) < 0 && !a.signed_in);
        TEST_CHECK(afv_sync_sign_out() == 0 && afv_sync_account_load(&a) == 0 && !a.signed_in);
    }
}

TEST_LIST = {
    {"it_cannot_sync_and_says_so", it_cannot_sync_and_says_so},
    {NULL, NULL},
};

int main(int argc, char **argv)
{
    if (!afv_test_tmpdir("engine-none"))
        return 2;
    return acutest_main(argc, argv);
}
