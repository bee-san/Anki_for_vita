/* The app's log (src/app/applog.c): a line with the Vita's local time, its folders made, a line cut
 * at its cap, the rotation at AFV_LOG_CAP (one older file kept), nothing written while it is off. */
#define main acutest_main
#include "acutest.h"
#undef main
#include "test_tmpdir.h"
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "applog.h"
#include "paths.h"
#include "sdk.h"

static char card[PATH_MAX];

static void fresh_card(void)
{
    TEST_ASSERT(afv_test_tmpdir_new(card, sizeof(card)) != NULL && chdir(card) == 0);
    TEST_ASSERT(mkdir("ux0:data", 0777) == 0);
    afv_test_io_reset();
    afv_test_sdk_reset();
    afv_log_enable(1);
}

static long size_of(const char *path)
{
    struct stat st;
    return stat(path, &st) ? -1 : (long)st.st_size;
}

static void read_all(const char *path, char *out, size_t cap)
{
    FILE *f = fopen(path, "rb");
    size_t n = 0;
    if (f) {
        n = fread(out, 1, cap - 1, f);
        fclose(f);
    }
    out[n] = '\0';
}

static void a_line_with_its_time(void)
{
    char text[1024], longest[1000];
    fresh_card();
    afv_test_sdk.utc = 1792400000; /* 2026-10-19 08:53:20 UTC */
    afv_test_sdk.local_offset_s = 3600;
    afv_log("sync: rc=%d", -121);
    read_all(AFV_APP_LOG, text, sizeof(text));
    TEST_CHECK_(!strcmp(text, "2026-10-19 09:53:20 sync: rc=-121\n"), "%s", text);
    /* a line over its cap is cut, and still ends its line */
    memset(longest, 'x', sizeof(longest) - 1);
    longest[sizeof(longest) - 1] = '\0';
    afv_log("%s", longest);
    read_all(AFV_APP_LOG, text, sizeof(text));
    TEST_CHECK(size_of(AFV_APP_LOG) == 34 + AFV_LOG_LINE - 1 && text[strlen(text) - 1] == '\n');
    /* off: nothing */
    afv_log_enable(0);
    afv_log("never");
    read_all(AFV_APP_LOG, text, sizeof(text));
    TEST_CHECK(!strstr(text, "never"));
}

static void it_rotates_at_its_cap(void)
{
    char line[200], text[1024];
    long before;
    fresh_card();
    memset(line, 'y', sizeof(line) - 1);
    line[sizeof(line) - 1] = '\0';
    while (size_of(AFV_APP_LOG) < 0 || size_of(AFV_APP_LOG) + 300 <= AFV_LOG_CAP)
        afv_log("%s", line);
    before = size_of(AFV_APP_LOG);
    TEST_CHECK(before <= AFV_LOG_CAP && size_of(AFV_APP_LOG_OLD) < 0);
    for (int i = 0; i < 3; i++)
        afv_log("%s", line);
    TEST_CHECK_(size_of(AFV_APP_LOG_OLD) > AFV_LOG_CAP - 1000 && size_of(AFV_APP_LOG_OLD) <= AFV_LOG_CAP,
                "the older log: %ld B", size_of(AFV_APP_LOG_OLD));
    TEST_CHECK(size_of(AFV_APP_LOG) > 0 && size_of(AFV_APP_LOG) < 1000);
    /* again: one older file at most */
    while (size_of(AFV_APP_LOG) + 300 <= AFV_LOG_CAP)
        afv_log("%s", line);
    for (int i = 0; i < 3; i++) /* one of these goes over: the second rotation */
        afv_log("%s", line);
    afv_log("the newest");
    TEST_CHECK(size_of(AFV_APP_LOG) < (long)sizeof(text));
    read_all(AFV_APP_LOG, text, sizeof(text));
    TEST_CHECK(strstr(text, "the newest") && size_of(AFV_APP_LOG_OLD) > AFV_LOG_CAP - 1000 &&
               size_of(AFV_APP_LOG_OLD) <= AFV_LOG_CAP);
}

TEST_LIST = {
    {"a_line_with_its_time", a_line_with_its_time},
    {"it_rotates_at_its_cap", it_rotates_at_its_cap},
    {NULL, NULL},
};

int main(int argc, char **argv)
{
    if (!afv_test_tmpdir("applog"))
        return 2;
    return acutest_main(argc, argv);
}
