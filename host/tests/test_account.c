/* The account file (src/app/account.c) on the host: a save read back, every malformed file, a
 * failure at each of a save's steps and a power cut at each (the old account or the new one
 * afterwards, never a half file, never an unreadable one), sign out with leftovers, the endpoint's
 * host name, and the log (the real src/app/applog.c) holding no host key and no user name. The memory
 * card is real files in the suite's temporary directory behind the SDK's calls
 * (host/tests/stubs/sdk_io.c), with the Vita's rename (it does not replace a file that is there) and
 * the faults the tests choose. Each test runs in its own process (acutest's default). */
#define main acutest_main
#include "acutest.h"
#undef main
#include "test_tmpdir.h"
#include <psp2/io/dirent.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "account.h"
#include "applog.h"
#include "errors.h"
#include "sdk.h"

#define LOG AFV_APP_LOG
#define USER "learner@example.com"
#define HKEY "0123456789abcdef0123456789abcdef01234567"
#define USER2 "second.learner@example.org"
#define HKEY2 "fedcba9876543210fedcba9876543210fedcba98"
#define SERVER "https://anki.example.net:27701/"

/* ---------------- the memory card: host/tests/stubs/sdk_io.c, with its faults ---------------- */

#define mutations afv_test_io.mutations
#define fail_at afv_test_io.fail_at
#define dead_from afv_test_io.dead_from
#define last_failed_op afv_test_io.last_failed_op
#define last_failed afv_test_io.last_failed
#define fail_remove afv_test_io.fail_remove
#define fail_sync afv_test_io.fail_sync

/* ---------------- helpers ---------------- */

static void reset(void)
{
    char data[PATH_MAX];
    TEST_ASSERT(snprintf(data, sizeof(data), "%s/ux0:data", afv_test_tmpdir_path) < (int)sizeof(data));
    TEST_ASSERT(afv_test_remove_tree(data) == 0);
    TEST_ASSERT(mkdir(data, 0777) == 0 && mkdir(AFV_APP_ROOT, 0777) == 0);
    afv_test_io_reset();
    afv_test_io.watch = "account"; /* the account's files (log.txt's calls are not counted or failed) */
    afv_test_sdk_reset();
    afv_log_enable(1);
}
static int there(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0;
}
static long read_file(const char *path, char *out, size_t cap)
{
    FILE *f = fopen(path, "rb");
    size_t n;
    if (!f) {
        out[0] = '\0';
        return -1;
    }
    n = fread(out, 1, cap - 1, f);
    fclose(f);
    out[n] = '\0';
    return (long)n;
}
static void write_file(const char *path, const void *data, size_t n)
{
    FILE *f;
    mkdir(AFV_APP_PRIVATE, 0777);
    TEST_ASSERT((f = fopen(path, "wb")) != NULL);
    TEST_ASSERT(fwrite(data, 1, n, f) == n);
    fclose(f);
}
static void write_text(const char *path, const char *s) { write_file(path, s, strlen(s)); }
/* n bytes at p hold s */
static int holds(const void *p, size_t n, const char *s)
{
    size_t k = strlen(s);
    for (size_t i = 0; k <= n && i <= n - k; i++)
        if (!memcmp((const char *)p + i, s, k))
            return 1;
    return 0;
}
static int files_named(const char *prefix)
{
    DIR *d = opendir(AFV_APP_PRIVATE);
    struct dirent *e;
    int n = 0;
    if (!d)
        return 0;
    while ((e = readdir(d)))
        n += !strncmp(e->d_name, prefix, strlen(prefix));
    closedir(d);
    return n;
}
/* log.txt holds none of the secrets (NULL-terminated list). */
static void log_holds_no(const char *const *secrets)
{
    static char text[256 * 1024];
    read_file(LOG, text, sizeof(text));
    for (int i = 0; secrets[i]; i++)
        TEST_CHECK_(!strstr(text, secrets[i]), "log.txt holds '%s':\n%s", secrets[i], text);
}
static const char *const secrets[] = {USER, HKEY, USER2, HKEY2, "learner", "0123456789abcdef", "fedcba98",
                                      "anki.example.net", NULL};
/* The account loaded: signed in with these values (user NULL: signed out). */
static void loads_as(const char *endpoint, const char *user, int64_t last_sync)
{
    AfvSyncAccount a;
    char key[AFV_ACCOUNT_HKEY_MAX];
    memset(&a, 0x5A, sizeof(a));
    TEST_CHECK_(afv_account_load(&a) == 0, "load: %d", afv_account_load(&a));
    if (!user) {
        TEST_CHECK_(!a.signed_in && !a.endpoint[0] && !a.user[0] && !a.last_sync, "signed in as '%s'", a.user);
        return;
    }
    TEST_CHECK_(a.signed_in && !strcmp(a.endpoint, endpoint) && !strcmp(a.user, user) && a.last_sync == last_sync,
                "loaded %d '%s' '%s' %lld", a.signed_in, a.endpoint, a.user, (long long)a.last_sync);
    TEST_CHECK(afv_account_key(&a, key) == 0 && a.signed_in && !strcmp(a.user, user));
    TEST_CHECK(!strcmp(key, !strcmp(user, USER) ? HKEY : HKEY2));
}
static void unreadable(const char *what)
{
    AfvSyncAccount a;
    char key[AFV_ACCOUNT_HKEY_MAX];
    memset(key, 'k', sizeof(key));
    int rc = afv_account_load(&a);
    TEST_CHECK_(rc < 0 && !a.signed_in && !a.user[0] && !a.endpoint[0], "%s: load %d, signed in %d", what, rc,
                a.signed_in);
    rc = afv_account_key(&a, key);
    TEST_CHECK_(rc < 0 && !key[0] && !a.signed_in, "%s: key %d", what, rc);
}

/* ---------------- tests ---------------- */

/* A save writes the documented object; load gives everything but the key, the engine's reader the key
 * too; the longest values, a user name with Japanese and an escaped quote, and AnkiWeb for "". */
static void a_saved_account_loads_back(void)
{
    char text[4096], longest_endpoint[AFV_ENDPOINT_MAX], longest_user[AFV_USER_MAX],
        longest_key[AFV_ACCOUNT_HKEY_MAX], key[AFV_ACCOUNT_HKEY_MAX];
    AfvSyncAccount a;
    reset();
    loads_as(NULL, NULL, 0); /* no folder at all */
    TEST_ASSERT(afv_account_save(SERVER, USER, HKEY, 1791790205) == 0);
    TEST_CHECK(read_file(AFV_APP_ACCOUNT, text, sizeof(text)) > 0);
    TEST_CHECK_(!strcmp(text, "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":\"" USER "\",\"hkey\":\"" HKEY
                              "\",\"last_sync\":1791790205}\n"), "%s", text);
    loads_as(SERVER, USER, 1791790205);
    TEST_CHECK(!there(AFV_ACCOUNT_TMP) && !there(AFV_ACCOUNT_BAK));
    /* AfvSyncAccount has no room for the key: the page's view never holds it */
    TEST_CHECK(afv_account_load(&a) == 0 && !holds(&a, sizeof(a), HKEY));
    /* a second save replaces it (the backup made on the way is gone after) */
    TEST_ASSERT(afv_account_save("", USER2, HKEY2, 0) == 0);
    loads_as(AFV_ANKIWEB, USER2, 0);
    TEST_CHECK(!there(AFV_ACCOUNT_TMP) && !there(AFV_ACCOUNT_BAK) && files_named("account") == 1);
    /* the longest values, escaped characters, Japanese */
    memset(longest_endpoint, 'e', sizeof(longest_endpoint) - 1);
    memcpy(longest_endpoint, "https://", 8);
    longest_endpoint[sizeof(longest_endpoint) - 1] = '\0';
    memset(longest_user, '"', sizeof(longest_user) - 1);
    longest_user[sizeof(longest_user) - 1] = '\0';
    memset(longest_key, '\\', sizeof(longest_key) - 1);
    longest_key[sizeof(longest_key) - 1] = '\0';
    TEST_ASSERT(afv_account_save(longest_endpoint, longest_user, longest_key, 999999999999999999ll) == 0);
    TEST_CHECK(read_file(AFV_APP_ACCOUNT, text, sizeof(text)) <= AFV_ACCOUNT_MAX);
    TEST_MSG("%zu bytes", strlen(text));
    TEST_CHECK(afv_account_key(&a, key) == 0 && !strcmp(a.endpoint, longest_endpoint) &&
               !strcmp(a.user, longest_user) && !strcmp(key, longest_key) && a.last_sync == 999999999999999999ll);
    TEST_ASSERT(afv_account_save(SERVER, "学習者 \"テスト\" \\ ユーザー", HKEY, 7) == 0);
    TEST_CHECK(afv_account_load(&a) == 0 && !strcmp(a.user, "学習者 \"テスト\" \\ ユーザー") && a.last_sync == 7);
    /* the contract's own file, with no last_sync: never synced; another key order and white space */
    write_text(AFV_APP_ACCOUNT, "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":\"" USER "\",\"hkey\":\"" HKEY "\"}");
    loads_as(SERVER, USER, 0);
    write_text(AFV_APP_ACCOUNT, " \r\n{ \"hkey\" : \"" HKEY "\",\n \"last_sync\": 12, \"user\": \"" USER
                                 "\", \"v\": 1, \"endpoint\": \"" SERVER "\" }\n\n");
    loads_as(SERVER, USER, 12);
    log_holds_no(secrets);
}

/* Values the file never holds are refused before anything is written. */
static void values_that_are_refused(void)
{
    static const struct { const char *endpoint, *user, *hkey; long long last_sync; int rc; } bad[] = {
        {"https://a b/", USER, HKEY, 0, AFV_E_PARSE},       {"https://a\tb/", USER, HKEY, 0, AFV_E_PARSE},
        {"https://ä.example/", USER, HKEY, 0, AFV_E_PARSE}, {SERVER, "", HKEY, 0, AFV_E_PARSE},
        {SERVER, "a\nb", HKEY, 0, AFV_E_PARSE},             {SERVER, "a\x7f", HKEY, 0, AFV_E_PARSE},
        {SERVER, "\xc2\x85", HKEY, 0, AFV_E_PARSE},         {SERVER, "\xff\xfe", HKEY, 0, AFV_E_PARSE},
        {SERVER, "a\xe3\x81", HKEY, 0, AFV_E_PARSE},        {SERVER, USER, "", 0, AFV_E_PARSE},
        {SERVER, USER, "a b", 0, AFV_E_PARSE},              {SERVER, USER, "\x01", 0, AFV_E_PARSE},
        {SERVER, USER, HKEY, -1, AFV_E_PARSE},
    };
    char longest[400];
    reset();
    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        int rc = afv_account_save(bad[i].endpoint, bad[i].user, bad[i].hkey, bad[i].last_sync);
        TEST_CHECK_(rc == bad[i].rc, "case %u: %d", i, rc);
    }
    memset(longest, 'a', sizeof(longest) - 1);
    longest[sizeof(longest) - 1] = '\0';
    longest[AFV_ENDPOINT_MAX] = '\0';
    memcpy(longest, "https://", 8);
    TEST_CHECK(afv_account_save(longest, USER, HKEY, 0) == AFV_E_TOO_LARGE);
    longest[AFV_USER_MAX] = '\0';
    TEST_CHECK(afv_account_save(SERVER, longest, HKEY, 0) == AFV_E_TOO_LARGE);
    longest[AFV_ACCOUNT_HKEY_MAX] = '\0';
    TEST_CHECK(afv_account_save(SERVER, USER, longest, 0) == AFV_E_TOO_LARGE);
    TEST_CHECK(mutations == 0 && files_named("account") == 0); /* (the log's own line is in private/) */
    loads_as(NULL, NULL, 0);
    log_holds_no(secrets);
}

/* Every file that is not exactly an account, version 1, is unreadable: never signed in, never a key. */
static void every_malformed_file_is_unreadable(void)
{
    static const char *const bad[] = {
        "", " \n", "hello", "null", "[]", "[{\"v\":1}]", "\"text\"", "1",
        "{}", "{\"v\":1}",
        /* the version */
        "{\"endpoint\":\"" SERVER "\",\"user\":\"" USER "\",\"hkey\":\"" HKEY "\"}",
        "{\"v\":2,\"endpoint\":\"" SERVER "\",\"user\":\"" USER "\",\"hkey\":\"" HKEY "\"}",
        "{\"v\":\"1\",\"endpoint\":\"" SERVER "\",\"user\":\"" USER "\",\"hkey\":\"" HKEY "\"}",
        "{\"v\":1.0,\"endpoint\":\"" SERVER "\",\"user\":\"" USER "\",\"hkey\":\"" HKEY "\"}",
        "{\"v\":-1,\"endpoint\":\"" SERVER "\",\"user\":\"" USER "\",\"hkey\":\"" HKEY "\"}",
        "{\"v\":true,\"endpoint\":\"" SERVER "\",\"user\":\"" USER "\",\"hkey\":\"" HKEY "\"}",
        /* a missing or wrong value */
        "{\"v\":1,\"user\":\"" USER "\",\"hkey\":\"" HKEY "\"}",
        "{\"v\":1,\"endpoint\":\"" SERVER "\",\"hkey\":\"" HKEY "\"}",
        "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":\"" USER "\"}",
        "{\"v\":1,\"endpoint\":7,\"user\":\"" USER "\",\"hkey\":\"" HKEY "\"}",
        "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":[\"" USER "\"],\"hkey\":\"" HKEY "\"}",
        "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":\"" USER "\",\"hkey\":null}",
        "{\"v\":1,\"endpoint\":\"\",\"user\":\"" USER "\",\"hkey\":\"" HKEY "\"}",
        "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":\"\",\"hkey\":\"" HKEY "\"}",
        "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":\"" USER "\",\"hkey\":\"\"}",
        "{\"v\":1,\"endpoint\":\"https://a b/\",\"user\":\"" USER "\",\"hkey\":\"" HKEY "\"}",
        "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":\"a\\nb\",\"hkey\":\"" HKEY "\"}",
        "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":\"a\\u0000b\",\"hkey\":\"" HKEY "\"}",
        "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":\"a\\u001fb\",\"hkey\":\"" HKEY "\"}",
        "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":\"a\\tb\",\"hkey\":\"" HKEY "\"}",
        "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":\"\xff\",\"hkey\":\"" HKEY "\"}",
        "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":\"" USER "\",\"hkey\":\"a b\"}",
        "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":\"" USER "\",\"hkey\":\"" HKEY "\",\"last_sync\":-5}",
        "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":\"" USER "\",\"hkey\":\"" HKEY "\",\"last_sync\":\"5\"}",
        "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":\"" USER "\",\"hkey\":\"" HKEY "\",\"last_sync\":5.5}",
        "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":\"" USER "\",\"hkey\":\"" HKEY "\",\"last_sync\":1234567890123456789}",
        /* keys: unknown, twice */
        "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":\"" USER "\",\"hkey\":\"" HKEY "\",\"password\":\"x\"}",
        "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":\"" USER "\",\"hkey\":\"" HKEY "\",\"hkey\":\"" HKEY2 "\"}",
        /* more than one object, something after it, not closed */
        "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":\"" USER "\",\"hkey\":\"" HKEY "\"}{}",
        "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":\"" USER "\",\"hkey\":\"" HKEY "\"} x",
        "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":\"" USER "\",\"hkey\":\"" HKEY "\"",
    };
    char valid[512], longest[AFV_ACCOUNT_HKEY_MAX + 2];
    reset();
    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        char what[32];
        write_text(AFV_APP_ACCOUNT, bad[i]);
        snprintf(what, sizeof(what), "case %u", i);
        unreadable(what);
    }
    /* a NUL inside */
    snprintf(valid, sizeof(valid), "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":\"" USER "\",\"hkey\":\"" HKEY "\"}");
    {
        char with_nul[512];
        size_t n = strlen(valid);
        memcpy(with_nul, valid, n + 1);
        with_nul[30] = '\0';
        write_file(AFV_APP_ACCOUNT, with_nul, n);
        unreadable("a NUL byte");
    }
    /* a key one byte too long for the reader */
    memset(longest, 'k', sizeof(longest) - 1);
    longest[AFV_ACCOUNT_HKEY_MAX] = '\0';
    {
        char text[600];
        snprintf(text, sizeof(text), "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":\"" USER "\",\"hkey\":\"%s\"}", longest);
        write_text(AFV_APP_ACCOUNT, text);
        unreadable("a key too long");
    }
    /* every cut of a whole account file: none is an account but the file itself (and it without its last
     * line break) */
    TEST_ASSERT(afv_account_save(SERVER, USER, HKEY, 1791790205) == 0);
    {
        char whole[1024];
        long n = read_file(AFV_APP_ACCOUNT, whole, sizeof(whole));
        TEST_ASSERT(n > 10 && whole[n - 1] == '\n');
        for (long cut = 0; cut < n - 1; cut++) {
            char what[32];
            write_file(AFV_APP_ACCOUNT, whole, (size_t)cut);
            snprintf(what, sizeof(what), "cut at %ld", cut);
            unreadable(what);
        }
        write_file(AFV_APP_ACCOUNT, whole, (size_t)(n - 1));
        loads_as(SERVER, USER, 1791790205);
    }
    /* longer than the limit: white space after a valid object */
    {
        static char big[AFV_ACCOUNT_MAX + 64];
        size_t n = strlen(valid);
        memcpy(big, valid, n);
        memset(big + n, ' ', sizeof(big) - n);
        write_file(AFV_APP_ACCOUNT, big, AFV_ACCOUNT_MAX + 1);
        unreadable("one byte over the limit");
        write_file(AFV_APP_ACCOUNT, big, AFV_ACCOUNT_MAX);
        loads_as(SERVER, USER, 0); /* at the limit: an account */
        write_file(AFV_APP_ACCOUNT, big, sizeof(big));
        unreadable("over the limit");
    }
    /* nested brackets: more tokens than the reader's room, refused without reading past it */
    {
        static char deep[AFV_ACCOUNT_MAX];
        memset(deep, '[', sizeof(deep));
        write_file(AFV_APP_ACCOUNT, deep, sizeof(deep));
        unreadable("nested brackets");
    }
    /* a directory where the file should be */
    unlink(AFV_APP_ACCOUNT);
    TEST_ASSERT(mkdir(AFV_APP_ACCOUNT, 0777) == 0);
    unreadable("a directory");
    rmdir(AFV_APP_ACCOUNT);
    /* the backup read when the file is missing: unreadable when it is malformed too */
    write_text(AFV_ACCOUNT_BAK, "{\"v\":1}");
    unreadable("a malformed backup");
    TEST_CHECK(afv_account_sign_out() == 0);
    loads_as(NULL, NULL, 0);
    log_holds_no(secrets);
}

/* One run of a save of USER2's account over before (USER's, or none) with a fault: the account
 * afterwards is the old one or the new one, whole, and what the save returned says which. */
static void check_save(int old, int with_backup, int fault, int crash)
{
    int rc;
    AfvSyncAccount a;
    reset();
    if (old)
        TEST_ASSERT(afv_account_save(SERVER, USER, HKEY, 100) == 0);
    if (with_backup) /* a leftover from an earlier interrupted save, with its own (old) key */
        write_text(AFV_ACCOUNT_BAK, "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":\"" USER "\",\"hkey\":\"" HKEY "\"}");
    mutations = 0;
    if (crash)
        dead_from = fault;
    else
        fail_at = fault;
    rc = afv_account_save("", USER2, HKEY2, 200);
    dead_from = fail_at = 0; /* the card works again: the next start */
    TEST_CHECK_(afv_account_load(&a) == 0, "fault %d (%s), %s: unreadable afterwards", fault, last_failed,
                crash ? "a power cut" : "a failed call");
    if (!a.signed_in) {
        TEST_CHECK_(!old && !with_backup && rc < 0, "fault %d (%s): signed out, rc %d", fault, last_failed, rc);
    } else if (!strcmp(a.user, USER2)) {
        loads_as(AFV_ANKIWEB, USER2, 200);
    } else {
        TEST_CHECK_(old || with_backup, "fault %d: an account from nowhere", fault);
        TEST_CHECK_(rc < 0, "fault %d (%s): the old account, but the save said %d", fault, last_failed, rc);
        loads_as(SERVER, USER, old ? 100 : 0);
    }
    if (rc == 0)
        TEST_CHECK_(a.signed_in && !strcmp(a.user, USER2), "fault %d (%s): saved, but %s", fault, last_failed, a.user);
    if (!crash && rc < 0)
        TEST_CHECK_(!there(AFV_ACCOUNT_TMP), "fault %d (%s): the temporary file was left", fault, last_failed);
    /* a failed call is logged with its step; never the values */
    if (!crash && last_failed_op) {
        static char text[64 * 1024];
        read_file(LOG, text, sizeof(text));
        TEST_CHECK_(strstr(text, "sync account: ") && strstr(text, " failed 0x80010005"), "fault %d (%s) not logged:\n%s",
                    fault, last_failed, text);
    }
    log_holds_no(secrets);
}

/* A save's mutating calls, numbered: each one failing alone, and a power cut at each, with an old account
 * or none, and with an earlier save's leftover backup. */
static void a_failed_step_leaves_the_old_account_or_the_new(void)
{
    int calls[2][2];
    for (int old = 0; old < 2; old++)
        for (int backup = 0; backup < 2; backup++) {
            reset();
            if (old)
                TEST_ASSERT(afv_account_save(SERVER, USER, HKEY, 100) == 0);
            if (backup)
                write_text(AFV_ACCOUNT_BAK, "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":\"" USER "\",\"hkey\":\"" HKEY "\"}");
            mutations = 0;
            TEST_ASSERT(afv_account_save("", USER2, HKEY2, 200) == 0);
            calls[old][backup] = mutations;
            /* the temporary file's open, write, flush and close, its rename and the card's sync (6); with
             * an old file, its rename to the backup's name, after removing a backup there (old + backup),
             * and once the new file is in place the backup's removal and a sync */
            TEST_CHECK_(mutations == 6 + (old ? 3 + backup : backup ? 2 : 0), "old %d, backup %d: %d calls", old,
                        backup, mutations);
            for (int k = 1; k <= calls[old][backup] + 1; k++) {
                check_save(old, backup, k, 0);
                check_save(old, backup, k, 1);
            }
        }
    /* the failure named in each case: a rename that fails after the old file became the backup puts it back */
    reset();
    TEST_ASSERT(afv_account_save(SERVER, USER, HKEY, 100) == 0);
    for (int k = 1; k < 16; k++) {
        reset();
        TEST_ASSERT(afv_account_save(SERVER, USER, HKEY, 100) == 0);
        mutations = 0;
        fail_at = k;
        int rc = afv_account_save("", USER2, HKEY2, 200);
        fail_at = 0;
        if (!strcmp(last_failed, "rename") && rc < 0 && there(AFV_APP_ACCOUNT)) {
            loads_as(SERVER, USER, 100);
            TEST_CHECK(!there(AFV_ACCOUNT_BAK) || there(AFV_APP_ACCOUNT));
        }
    }
}

/* Sign out removes the account, its temporary and backup copies and any other copy of it, keeps the
 * other files (the Vita's collection), and says when a removal failed. */
static void sign_out_removes_every_copy(void)
{
    reset();
    TEST_CHECK(afv_account_sign_out() == 0); /* nothing to remove, no folder */
    TEST_ASSERT(afv_account_save(SERVER, USER, HKEY, 100) == 0);
    write_text(AFV_ACCOUNT_TMP, "{\"v\":1,\"hkey\":\"" HKEY2 "\"");
    write_text(AFV_ACCOUNT_BAK, "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":\"" USER "\",\"hkey\":\"" HKEY "\"}");
    write_text(AFV_APP_PRIVATE "/account.json.tmp-2", HKEY);
    write_text(AFV_APP_PRIVATE "/account.json.old", HKEY2);
    write_text(AFV_APP_COLLECTION, "SQLite format 3");
    write_text(AFV_APP_PRIVATE "/accounts.txt", "not ours");
    TEST_ASSERT(mkdir(AFV_APP_PRIVATE "/account.json.d", 0777) == 0); /* a folder: not a copy, left */
    TEST_CHECK(afv_account_sign_out() == 0);
    TEST_CHECK(files_named("account.json") == 1 && there(AFV_APP_PRIVATE "/account.json.d"));
    TEST_CHECK(there(AFV_APP_COLLECTION) && there(AFV_APP_PRIVATE "/accounts.txt"));
    loads_as(NULL, NULL, 0);
    /* a removal that fails, each of the three names and another copy: said (rc < 0) and logged, the
     * others still removed; signed out (the file itself gone) unless it was the one; again later, all gone */
    static const char *const names[] = {"account.json", "account.json.tmp", "account.json.bak", "account.json.old"};
    for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        static char text[64 * 1024];
        char path[128];
        AfvSyncAccount a;
        TEST_ASSERT(afv_account_save(SERVER, USER, HKEY, 100) == 0);
        write_text(AFV_ACCOUNT_TMP, HKEY);
        write_text(AFV_ACCOUNT_BAK, HKEY);
        write_text(AFV_APP_PRIVATE "/account.json.old", HKEY);
        fail_remove = names[i];
        TEST_CHECK_(afv_account_sign_out() == AFV_E_SYNC_LOCAL, "%s", names[i]);
        fail_remove = NULL;
        snprintf(path, sizeof(path), AFV_APP_PRIVATE "/%s", names[i]);
        TEST_CHECK_(there(path) && files_named("account.json") == 2, "%s: %d left", names[i], files_named("account.json"));
        read_file(LOG, text, sizeof(text));
        TEST_CHECK_(strstr(text, " failed 0x80010005") && strstr(text, "a file could not be removed"), "%s", text);
        TEST_CHECK_(afv_account_load(&a) == (i == 0 ? AFV_E_SYNC_LOCAL : 0) || !a.signed_in || i == 0,
                    "%s: still signed in", names[i]);
        TEST_CHECK(afv_account_sign_out() == 0 && files_named("account.json") == 1);
        loads_as(NULL, NULL, 0);
    }
    /* a folder that cannot be listed: the three names still go, and it is said */
    TEST_ASSERT(afv_account_save(SERVER, USER, HKEY, 100) == 0);
    afv_test_io.fail_dopen = "private";
    TEST_CHECK(afv_account_sign_out() == AFV_E_SYNC_LOCAL);
    afv_test_io.fail_dopen = NULL;
    loads_as(NULL, NULL, 0);
    /* the card's sync after it fails: said, though the files are gone */
    TEST_ASSERT(afv_account_save(SERVER, USER, HKEY, 100) == 0);
    fail_sync = 1;
    TEST_CHECK(afv_account_sign_out() == AFV_E_SYNC_LOCAL);
    fail_sync = 0;
    loads_as(NULL, NULL, 0);
    log_holds_no(secrets);
}

/* The host name the page shows and logs: never a path, a port, a user name or a password. */
static void the_host_name_never_carries_more(void)
{
    static const char *const cases[][2] = {
        {"https://sync.ankiweb.net/", "sync.ankiweb.net"}, {"https://sync14.ankiweb.net/sync/", "sync14.ankiweb.net"},
        {"https://anki.example.net:27701/private/path/", "anki.example.net"},
        {"https://user:secret@anki.example.net:27701/x", "anki.example.net"},
        {"https://a@b@host.example/", "host.example"}, {"http://192.168.1.10:8080/", "192.168.1.10"},
        {"https://[2001:db8::1]:27701/", "[2001:db8::1]"}, {"https://host?x=y", "host"}, {"https://host#frag", "host"},
        {"ftp://host/", ""}, {"host.example", ""}, {"", ""}, {"https://", ""},
    };
    char host[64], tiny[5];
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        afv_endpoint_host(cases[i][0], host, sizeof(host));
        TEST_CHECK_(!strcmp(host, cases[i][1]), "'%s': '%s'", cases[i][0], host);
    }
    afv_endpoint_host("https://anki.example.net/", tiny, sizeof(tiny));
    TEST_CHECK(!strcmp(tiny, "anki"));
    afv_endpoint_host(NULL, host, sizeof(host));
    TEST_CHECK(!host[0]);
    TEST_CHECK(afv_endpoint_is_ankiweb(AFV_ANKIWEB) && afv_endpoint_is_ankiweb("https://SYNC3.AnkiWeb.net/"));
    TEST_CHECK(afv_endpoint_is_ankiweb("https://ankiweb.net/"));
    TEST_CHECK(!afv_endpoint_is_ankiweb("https://ankiweb.net.example.com/") &&
               !afv_endpoint_is_ankiweb("https://notankiweb.net/") && !afv_endpoint_is_ankiweb(SERVER) &&
               !afv_endpoint_is_ankiweb(""));
}

TEST_LIST = {
    {"a_saved_account_loads_back", a_saved_account_loads_back},
    {"values_that_are_refused", values_that_are_refused},
    {"every_malformed_file_is_unreadable", every_malformed_file_is_unreadable},
    {"a_failed_step_leaves_the_old_account_or_the_new", a_failed_step_leaves_the_old_account_or_the_new},
    {"sign_out_removes_every_copy", sign_out_removes_every_copy},
    {"the_host_name_never_carries_more", the_host_name_never_carries_more},
    {NULL, NULL},
};

int main(int argc, char **argv)
{
    const char *dir = afv_test_tmpdir("account");
    if (!dir || chdir(dir) < 0)
        return 2;
    return acutest_main(argc, argv);
}
