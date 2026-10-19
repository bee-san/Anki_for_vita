/* The Inbox page's counts (src/app/counts.c) over a memory card of files laid out as
 * docs/interface.md's: clients' inbox notes and their outbox results of every status, the files a
 * reader skips (*.tmp, bad names, folders), a result found under its .old name, unreadable results,
 * more clients than the page lists, a stop half way, the scan's limit, and a directory that cannot be
 * read. */
#define main acutest_main
#include "acutest.h"
#undef main
#include "test_tmpdir.h"
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "errors.h"
#include "counts.h"
#include "paths.h"
#include "sdk.h"

static char card[PATH_MAX];

/* An empty card in a new directory of the suite's, the current directory. */
static void reset(void)
{
    TEST_ASSERT(afv_test_tmpdir_new(card, sizeof(card)) != NULL);
    TEST_ASSERT(chdir(card) == 0);
    TEST_ASSERT(mkdir("ux0:data", 0777) == 0 && mkdir(AFV_APP_ROOT, 0777) == 0);
    afv_test_io_reset();
    afv_test_sdk_reset();
}

static void put(const char *path, const char *text)
{
    FILE *f;
    char dir[PATH_MAX];
    const char *slash = strrchr(path, '/');
    /* its folders */
    for (const char *p = strchr(path, '/'); p && p <= slash; p = strchr(p + 1, '/')) {
        snprintf(dir, sizeof(dir), "%.*s", (int)(p - path), path);
        mkdir(dir, 0777);
    }
    TEST_ASSERT((f = fopen(path, "wb")) != NULL);
    TEST_ASSERT(fputs(text, f) >= 0);
    fclose(f);
}

static void note(const char *client, const char *id)
{
    char path[PATH_MAX];
    snprintf(path, sizeof(path), AFV_APP_INBOX "/%s/%s.json", client, id);
    put(path, "{\"v\":1,\"id\":\"x\",\"fields\":{\"Expression\":\"\xe7\x8c\xab\"}}");
}

static void result(const char *client, const char *id, const char *status, int synced)
{
    char path[PATH_MAX], text[256];
    snprintf(path, sizeof(path), AFV_APP_OUTBOX "/%s/%s.json", client, id);
    snprintf(text, sizeof(text), "{\"v\":1,\"id\":\"%s\",\"status\":\"%s\",\"synced\":%s,\"note_id\":1,\"time\":2,\"message\":\"\"}",
             id, status, synced ? "true" : "false");
    put(path, text);
}

static const AfvCountsClient *client(const AfvCounts *c, const char *name)
{
    for (int i = 0; i < c->clients; i++)
        if (!strcmp(c->c[i].name, name))
            return &c->c[i];
    return NULL;
}

/* Every status counted where it belongs; a note with a result is counted by its result. */
static void every_status_is_counted(void)
{
    AfvCounts c;
    const AfvCountsClient *r;
    reset();
    TEST_CHECK(afv_counts_waiting() == 0);
    TEST_CHECK(afv_counts_read(&c, NULL, NULL, NULL) == 0 && c.clients == 0 && !c.more_clients);
    note("rubi", "n1");                 /* waiting */
    note("rubi", "n2");                 /* waiting */
    note("rubi", "n3");
    result("rubi", "n3", "added", 0);   /* added, not on the server yet: its inbox file stays */
    note("rubi", "n4");
    result("rubi", "n4", "exists", 0);
    result("rubi", "n5", "added", 1);   /* final: the inbox file is gone */
    result("rubi", "n6", "exists", 1);
    result("rubi", "n7", "duplicate", 0);
    result("rubi", "n8", "rejected", 0);
    note("other-app_2", "a");
    result("other-app_2", "b", "added", 1);
    result("third", "c", "rejected", 0); /* a client in the outbox only */
    TEST_CHECK(afv_counts_waiting() == 5);
    TEST_ASSERT(afv_counts_read(&c, NULL, NULL, NULL) == 0);
    TEST_CHECK(c.clients == 3 && !c.more_clients && !c.truncated);
    /* by name */
    TEST_CHECK(!strcmp(c.c[0].name, "other-app_2") && !strcmp(c.c[1].name, "rubi") && !strcmp(c.c[2].name, "third"));
    TEST_ASSERT((r = client(&c, "rubi")) != NULL);
    TEST_CHECK_(r->waiting == 2 && r->unsynced == 2 && r->added == 2 && r->duplicate == 1 && r->rejected == 1 &&
                    !r->unreadable, "rubi: %d waiting, %d unsynced, %d added, %d duplicate, %d rejected, %d unreadable",
                r->waiting, r->unsynced, r->added, r->duplicate, r->rejected, r->unreadable);
    TEST_ASSERT((r = client(&c, "other-app_2")) != NULL);
    TEST_CHECK(r->waiting == 1 && r->added == 1 && !r->unsynced && !r->duplicate && !r->rejected);
    TEST_ASSERT((r = client(&c, "third")) != NULL);
    TEST_CHECK(!r->waiting && r->rejected == 1);
    TEST_CHECK_(c.files == 13, "%d entries", c.files); /* every entry of the clients' folders, read once */
}

/* What a reader skips: *.tmp files, names that are not a client's or a note's, folders, an upper-case id. */
static void what_is_not_a_note_is_skipped(void)
{
    AfvCounts c;
    const AfvCountsClient *r;
    reset();
    note("rubi", "ok");
    put(AFV_APP_INBOX "/rubi/half.json.tmp", "{");
    put(AFV_APP_INBOX "/rubi/Upper.json", "{}");           /* ids are lower case */
    put(AFV_APP_INBOX "/rubi/no-extension", "{}");
    put(AFV_APP_INBOX "/rubi/.json", "{}");
    put(AFV_APP_INBOX "/rubi/a.b.json", "{}");
    put(AFV_APP_INBOX "/rubi/media/x.jpg", "jpg");         /* the note's media folder */
    put(AFV_APP_INBOX "/rubi/notetypes/lapis.json", "{}"); /* and its note types */
    put(AFV_APP_INBOX "/Rubi/x.json", "{}");               /* not a client's name */
    put(AFV_APP_INBOX "/a-client-name-that-is-far-too-long/x.json", "{}");
    put(AFV_APP_INBOX "/stray.json", "{}");                /* a file where clients are folders */
    put(AFV_APP_OUTBOX "/rubi/ok.json.tmp", "{\"status\":\"added\"}");
    {
        char longest[80];
        memset(longest, 'a', 64);
        strcpy(longest + 64, ".json");
        char path[PATH_MAX];
        snprintf(path, sizeof(path), AFV_APP_INBOX "/rubi/%s", longest);
        put(path, "{}"); /* 64 characters: a note */
        memset(longest, 'a', 65);
        strcpy(longest + 65, ".json");
        snprintf(path, sizeof(path), AFV_APP_INBOX "/rubi/%s", longest);
        put(path, "{}"); /* 65: not one */
    }
    TEST_CHECK(afv_counts_waiting() == 2);
    TEST_ASSERT(afv_counts_read(&c, NULL, NULL, NULL) == 0);
    TEST_CHECK(c.clients == 1);
    TEST_ASSERT((r = client(&c, "rubi")) != NULL);
    TEST_CHECK_(r->waiting == 2 && !r->unsynced && !r->added && !r->unreadable, "%d waiting %d unreadable", r->waiting,
                r->unreadable);
    TEST_CHECK(afv_counts_valid_client("a") && afv_counts_valid_client("rubi_2-x") && !afv_counts_valid_client("") &&
               !afv_counts_valid_client("A") && !afv_counts_valid_client("a.b") &&
               !afv_counts_valid_client("123456789012345678901234567890123"));
}

/* A result under its .old name (a writer stopped between its renames) counts, once; unreadable ones
 * are counted as such. */
static void old_and_unreadable_results(void)
{
    AfvCounts c;
    const AfvCountsClient *r;
    char big[AFV_COUNTS_RESULT_MAX + 64];
    reset();
    note("rubi", "a");
    put(AFV_APP_OUTBOX "/rubi/a.json.old", "{\"v\":1,\"status\":\"added\",\"synced\":false}"); /* only the .old */
    result("rubi", "b", "added", 1);
    put(AFV_APP_OUTBOX "/rubi/b.json.old", "{\"v\":1,\"status\":\"added\",\"synced\":false}"); /* the new one wins */
    put(AFV_APP_OUTBOX "/rubi/c.json", "not json");
    put(AFV_APP_OUTBOX "/rubi/d.json", "{\"v\":1,\"status\":\"lost\"}");
    put(AFV_APP_OUTBOX "/rubi/e.json", "{\"v\":1,\"status\":3}");
    put(AFV_APP_OUTBOX "/rubi/f.json", "[\"added\"]");
    put(AFV_APP_OUTBOX "/rubi/g.json", "");
    memset(big, ' ', sizeof(big) - 1);
    big[sizeof(big) - 1] = '\0';
    memcpy(big, "{\"status\":\"added\"}", 18);
    put(AFV_APP_OUTBOX "/rubi/h.json", big);  /* over the size a result is read at */
    put(AFV_APP_OUTBOX "/rubi/i.json", "{\"v\":1,\"status\":\"duplicate\",\"synced\":\"yes\"}");
    TEST_ASSERT(afv_counts_read(&c, NULL, NULL, NULL) == 0);
    TEST_ASSERT((r = client(&c, "rubi")) != NULL);
    TEST_CHECK_(!r->waiting && r->unsynced == 1 && r->added == 1 && r->duplicate == 1 && r->unreadable == 6,
                "%d waiting, %d unsynced, %d added, %d duplicate, %d unreadable", r->waiting, r->unsynced, r->added,
                r->duplicate, r->unreadable);
    /* a result that cannot be opened */
    afv_test_io.fail_open_read = "outbox/rubi/b.json";
    TEST_ASSERT(afv_counts_read(&c, NULL, NULL, NULL) == 0);
    TEST_CHECK(client(&c, "rubi")->added == 0 && client(&c, "rubi")->unreadable == 7);
}

/* A note with no result is unknown when the sync would leave it alone as a later version: the engine's
 * own rule (src/core/inbox.h afv_inbox_file_later: the malformed rules first, then a top-level "v" of 2
 * or more; docs/interface.md "Versions"). A "v" inside a nested value or a string, one that is not an
 * integer, a key twice, too deep a nesting or invalid UTF-8 is not a later version, and such a note is
 * waiting (the engine rejects what it cannot take). */
static void notes_of_another_version(void)
{
    static const struct { const char *text; int unknown; } cases[] = {
        {"{\"v\":2,\"id\":\"a\"}", 1},
        {" \n{ \"id\" : \"a\", \"v\" : 3 }", 1},
        {"{\"fields\":{\"v\":1},\"v\":7}", 1},
        {"{\"v\":1,\"v\":2}", 0},                                 /* a key twice: malformed (rejected) */
        {"{\"v\":1,\"id\":\"a\"}", 0},
        {"{\"v\":0}", 0},
        {"{\"v\":-1}", 0},
        {"{\"id\":\"a\",\"fields\":{\"v\":2}}", 0},              /* nested: not the note's */
        {"{\"tags\":[\"v\",{\"v\":9}],\"v\":1}", 0},
        {"{\"id\":\"\\\"v\\\":5\",\"v\":1}", 0},                   /* in a string, with escapes */
        {"{\"v\":\"2\"}", 0},                                     /* a string: malformed, the engine's */
        {"{\"v\":2.5}", 0},
        {"{\"v\":2,\"id\":\"\xff\"}", 0},                         /* not UTF-8 */
        {"{\"id\":\"a\"}", 0},                                    /* no v */
        {"[{\"v\":2}]", 0},                                       /* not an object */
        {"", 0},
    };
    AfvCounts c;
    reset();
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        char path[PATH_MAX];
        snprintf(path, sizeof(path), AFV_APP_INBOX "/rubi/n%u.json", i);
        put(path, cases[i].text);
    }
    TEST_ASSERT(afv_counts_read(&c, NULL, NULL, NULL) == 0);
    {
        const AfvCountsClient *r = client(&c, "rubi");
        int unknown = 0;
        for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
            unknown += cases[i].unknown;
        TEST_ASSERT(r != NULL);
        TEST_CHECK_(r->unknown == unknown && r->waiting == (int)(sizeof(cases) / sizeof(cases[0])) - unknown,
                    "%d unknown, %d waiting", r->unknown, r->waiting);
    }
    /* each alone, so that a wrong one is named */
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        char path[PATH_MAX];
        reset();
        snprintf(path, sizeof(path), AFV_APP_INBOX "/rubi/n.json");
        put(path, cases[i].text);
        TEST_ASSERT(afv_counts_read(&c, NULL, NULL, NULL) == 0);
        TEST_CHECK_(client(&c, "rubi")->unknown == cases[i].unknown, "'%s': unknown %d", cases[i].text,
                    client(&c, "rubi")->unknown);
    }
    /* nested deeper than the engine reads (a malformed file, whatever its v): waiting */
    {
        static char deep[400];
        size_t n = 0;
        reset();
        n += (size_t)snprintf(deep + n, sizeof(deep) - n, "{\"v\":2,\"x\":");
        for (int i = 0; i < 100; i++)
            deep[n++] = '[';
        for (int i = 0; i < 100; i++)
            deep[n++] = ']';
        deep[n++] = '}';
        deep[n] = '\0';
        put(AFV_APP_INBOX "/rubi/deep.json", deep);
        TEST_ASSERT(afv_counts_read(&c, NULL, NULL, NULL) == 0);
        TEST_CHECK(client(&c, "rubi")->unknown == 0 && client(&c, "rubi")->waiting == 1);
    }
    /* a note over the interface's 64 KiB: waiting (the engine rejects it) */
    {
        static char big[AFV_COUNTS_NOTE_MAX + 100];
        reset();
        memset(big, ' ', sizeof(big) - 1);
        big[sizeof(big) - 1] = '\0';
        memcpy(big, "{\"v\":2}", 7);
        put(AFV_APP_INBOX "/rubi/big.json", big);
        TEST_ASSERT(afv_counts_read(&c, NULL, NULL, NULL) == 0);
        TEST_CHECK(client(&c, "rubi")->unknown == 0 && client(&c, "rubi")->waiting == 1);
    }
}

/* More clients than the page lists: the first by name, the rest counted. */
static void more_clients_than_the_page_lists(void)
{
    AfvCounts c;
    reset();
    for (int i = AFV_COUNTS_CLIENTS + 4; i > 0; i--) { /* made in reverse order */
        char name[16];
        snprintf(name, sizeof(name), "c%02d", i);
        note(name, "x");
    }
    TEST_ASSERT(afv_counts_read(&c, NULL, NULL, NULL) == 0);
    TEST_CHECK(c.clients == AFV_COUNTS_CLIENTS && c.more_clients == 4);
    TEST_CHECK(!strcmp(c.c[0].name, "c01") && !strcmp(c.c[AFV_COUNTS_CLIENTS - 1].name, "c16"));
    for (int i = 0; i < c.clients; i++)
        TEST_CHECK(c.c[i].waiting == 1);
    TEST_CHECK(afv_counts_waiting() == AFV_COUNTS_CLIENTS + 4);
}

static int stop_after, polls;
static int stop_soon(void *ud)
{
    (void)ud;
    return ++polls > stop_after;
}
static int progress_calls, progress_last;
static void on_progress(void *ud, int files)
{
    (void)ud;
    progress_calls++;
    progress_last = files;
}

/* A stop half way returns AFV_E_CANCELLED; progress goes up to the files read. */
static void a_stop_and_the_progress(void)
{
    AfvCounts c;
    reset();
    for (int i = 0; i < 40; i++) {
        char id[8];
        snprintf(id, sizeof(id), "n%d", i);
        note("rubi", id);
    }
    stop_after = 10;
    polls = progress_calls = 0;
    TEST_CHECK(afv_counts_read(&c, stop_soon, on_progress, NULL) == AFV_E_CANCELLED && c.rc == AFV_E_CANCELLED);
    TEST_CHECK(c.files <= 11);
    stop_after = 1000000;
    polls = progress_calls = 0;
    TEST_CHECK(afv_counts_read(&c, stop_soon, on_progress, NULL) == 0 && c.files == 40);
    TEST_CHECK(progress_calls >= 2 && progress_last == 40);
}

/* A folder that cannot be read: AFV_E_SYNC_LOCAL, logged with its place, never a file's name. */
static void an_unreadable_folder(void)
{
    AfvCounts c;
    reset();
    note("rubi", "secretword");
    afv_test_io.fail_dopen = "inbox/rubi";
    TEST_CHECK(afv_counts_read(&c, NULL, NULL, NULL) == AFV_E_SYNC_LOCAL);
    TEST_CHECK(afv_counts_waiting() == AFV_E_SYNC_LOCAL);
    afv_test_io.fail_dopen = NULL;
    afv_test_io.fail_dread = "inbox";
    TEST_CHECK(afv_counts_read(&c, NULL, NULL, NULL) == AFV_E_SYNC_LOCAL);
    afv_test_io.fail_dread = NULL;
    {
        char text[8192] = "";
        FILE *f = fopen(AFV_APP_LOG, "rb");
        if (f) {
            text[fread(text, 1, sizeof(text) - 1, f)] = '\0';
            fclose(f);
        }
        TEST_CHECK_(strstr(text, "inbox: a client's inbox cannot be listed") && !strstr(text, "secretword") &&
                        !strstr(text, "rubi"), "%s", text);
    }
}

TEST_LIST = {
    {"every_status_is_counted", every_status_is_counted},
    {"what_is_not_a_note_is_skipped", what_is_not_a_note_is_skipped},
    {"old_and_unreadable_results", old_and_unreadable_results},
    {"notes_of_another_version", notes_of_another_version},
    {"more_clients_than_the_page_lists", more_clients_than_the_page_lists},
    {"a_stop_and_the_progress", a_stop_and_the_progress},
    {"an_unreadable_folder", an_unreadable_folder},
    {NULL, NULL},
};

int main(int argc, char **argv)
{
    if (!afv_test_tmpdir("counts"))
        return 2;
    return acutest_main(argc, argv);
}
