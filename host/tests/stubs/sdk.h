/* What the host tests control and observe of the SDK the app calls (host/tests/stubs/sdk_io.c: the
 * memory card; sdk.c: the clock, input, threads, memory blocks, the PS button lock, the keyboard,
 * libvita2d's drawing). The Vita build never includes it. */
#ifndef AFV_TEST_SDK_H
#define AFV_TEST_SDK_H
#include <stdint.h>
#include <psp2/ctrl.h>
#include <psp2/display.h>
#include <psp2/ime_dialog.h>
#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/registrymgr.h>
#include <psp2/rtc.h>
#include <psp2/shellutil.h>
#include <psp2/sysmodule.h>
#include <psp2/touch.h>
#include <vita2d.h>

#define AFV_TEST_EIO 0x80010005u
#define AFV_TEST_EBADF 0x80010009u
#define AFV_TEST_EEXIST 0x80010011u
#define AFV_TEST_EMFILE 0x80010018u
#define AFV_TEST_NO_MEMORY 0x80024302u   /* SCE_KERNEL_ERROR_NO_FREE_PHYSICAL_PAGE */
#define AFV_TEST_KERNEL_ERROR 0x80020001u /* SCE_KERNEL_ERROR_ERROR */

/* ---------------- the memory card (sdk_io.c) ---------------- */
typedef struct {
    /* A mutating call (an open for writing, a write, a flush, a close of a written file, a remove, a
     * rename) on a path holding `watch` (NULL: every path), or any sync of the card, is numbered from 1:
     * fail_at fails that one call (no effect); dead_from fails it and every one after it, as a power cut
     * would (a write there writes half its bytes first). */
    const char *watch;
    int mutations, fail_at, dead_from, last_failed_op;
    char last_failed[64];
    const char *fail_remove;    /* a remove of a watched path ending in this fails */
    int fail_sync;              /* every sync of the card fails */
    const char *fail_dopen;     /* a directory open of a path holding this fails */
    const char *fail_dread;     /* a directory read of a path holding this fails */
    const char *fail_open_read; /* a read-only open of a path holding this fails */
    int opens, writes_opened, syncs, dreads;
} AfvTestIo;
extern AfvTestIo afv_test_io;
void afv_test_io_reset(void);

/* ---------------- the rest (sdk.c) ---------------- */
typedef struct {
    int x, y;
    unsigned color;
    float px; /* the size the app asked for: scale x the stub's 18-unit em */
    int clipped, clip_top, clip_bottom;
    char s[320];
} AfvTestText;
typedef struct { int x, y, w, h; unsigned color; } AfvTestRect;
typedef struct {
    AfvTestText text[128];
    int texts;
    AfvTestRect rect[192];
    int rects;
} AfvTestFrame;

typedef struct {
    uint32_t type, option, textbox, max;
    char title[160], initial[1024];
    int input_wiped_at_term; /* the dialog's buffer was all zeros when the app ended the dialog */
} AfvTestImeCall;

typedef struct {
    /* the clock: sceKernelGetProcessTimeWide's us; sceRtc's seconds UTC and the local offset */
    uint64_t now_us;
    int64_t utc;
    int local_offset_s;
    /* input, read by the app every frame */
    unsigned buttons;
    unsigned char ly;  /* the left stick's y, 128 at rest */
    int touch, touch_x, touch_y; /* a finger on the front panel at screen pixels */
    int button_assign; /* /CONFIG/SYSTEM/button_assign: 1 (× enters, the default here) or 0 */
    /* threads */
    int threads_created, threads_started, threads_joined, threads_deleted, threads_alive;
    int thread_fail_create, thread_fail_start;
    SceSize last_stack;
    int last_priority, last_affinity;
    char last_thread_name[32];
    /* memory blocks */
    int blocks_alive, blocks_allocated, blocks_freed, block_refuse, block_misaligned;
    int free_user, free_cdram, free_phycont, free_rc; /* sceKernelGetFreeMemorySize's answer */
    SceSize last_block_size;
    int last_block_type;
    /* the PS button and power-off menu lock; the auto-suspend ticks */
    int shell_locked, lock_calls, unlock_calls, lock_fail, power_ticks, shell_init_events;
    /* the keyboard: the calls so far */
    AfvTestImeCall ime[24];
    int ime_calls, ime_terms, ime_module_loads, ime_module_unloads;
    /* libvita2d */
    int vita2d_inits, vita2d_finis, frames, dialog_updates, fonts_loaded, fonts_freed, font_fails;
    int rendering_waits;
    /* the process */
    int exited, exit_status, vblanks;
} AfvTestSdk;
extern AfvTestSdk afv_test_sdk;
/* The last whole frame drawn (vita2d_start_drawing .. vita2d_end_drawing). */
extern AfvTestFrame afv_test_frame;
void afv_test_sdk_reset(void);

/* The keyboard's next reply: SCE_IME_DIALOG_BUTTON_ENTER with text (UTF-8), or _CLOSE (cancelled);
 * init_rc < 0 makes sceImeDialogInit fail. Replies are used in order; with none left the keyboard
 * is closed (cancelled). */
void afv_test_ime_reply(int button, const char *text, int init_rc);
int afv_test_ime_replies_left(void);

/* Called at each sceDisplayWaitVblankStart (main()'s loop): the test's script of input. */
extern void (*afv_test_vblank_hook)(void);

#endif
