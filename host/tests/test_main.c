/* The Vita entry (src/app/main.c) on the host: its loop draws a frame each vblank until Cancel, then
 * it quits (vita2d_fini, the process' exit 0); with no system font it exits with 1 at once; the
 * heap it asks newlib for; the platform it gives the engine. */
#define main acutest_main
#include "acutest.h"
#undef main
#include "test_tmpdir.h"
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "fake_engine.h"
#include "paths.h"
#include "sdk.h"

int afv_vita_main(void);
extern int _newlib_heap_size_user;

static char card[PATH_MAX];
static int vblanks_before_cancel;

static void fresh_card(void)
{
    TEST_ASSERT(afv_test_tmpdir_new(card, sizeof(card)) != NULL);
    TEST_ASSERT(chdir(card) == 0);
    TEST_ASSERT(mkdir("ux0:data", 0777) == 0);
    afv_test_io_reset();
    afv_test_sdk_reset();
    afv_fake_reset();
}

/* Each vblank: the clock on a frame; Cancel pressed after a few. */
static void vblank(void)
{
    afv_test_sdk.now_us += 16667;
    afv_test_sdk.buttons = afv_test_sdk.vblanks >= vblanks_before_cancel ? SCE_CTRL_CIRCLE : 0;
}

static void the_loop_runs_until_cancel(void)
{
    fresh_card();
    vblanks_before_cancel = 30;
    afv_test_vblank_hook = vblank;
    TEST_CHECK(afv_vita_main() == 0);
    TEST_CHECK_(afv_test_sdk.frames == 30 && afv_test_sdk.vblanks == 30, /* the 31st leaves before it draws */ "%d frames, %d vblanks", afv_test_sdk.frames,
                afv_test_sdk.vblanks);
    TEST_CHECK(afv_test_sdk.exited == 1 && afv_test_sdk.exit_status == 0);
    TEST_CHECK(afv_test_sdk.vita2d_inits == 1 && afv_test_sdk.vita2d_finis == 1 && afv_test_sdk.fonts_freed == 1);
    TEST_CHECK(afv_test_sdk.rendering_waits >= 1);
    /* the engine's platform: the Vita's root, its files, the app's log, the clock (seconds UTC) */
    TEST_CHECK(afv_fake_started == 1 && !strcmp(afv_fake_platform.root, AFV_APP_ROOT) && afv_fake_platform.fs &&
               afv_fake_platform.fs->open && afv_fake_platform.log && afv_fake_platform.unix_time);
    TEST_CHECK(afv_fake_platform.unix_time(afv_fake_platform.ud) == afv_test_sdk.utc);
    /* newlib's heap: 16 MiB */
    TEST_CHECK(_newlib_heap_size_user == 16 * 1024 * 1024);
}

static void no_font_exits_with_1(void)
{
    fresh_card();
    afv_test_sdk.font_fails = 1;
    TEST_CHECK(afv_vita_main() == 1);
    TEST_CHECK(afv_test_sdk.exited == 1 && afv_test_sdk.exit_status == 1 && afv_test_sdk.frames == 0);
}

TEST_LIST = {
    {"the_loop_runs_until_cancel", the_loop_runs_until_cancel},
    {"no_font_exits_with_1", no_font_exits_with_1},
    {NULL, NULL},
};

int main(int argc, char **argv)
{
    if (!afv_test_tmpdir("main"))
        return 2;
    return acutest_main(argc, argv);
}
