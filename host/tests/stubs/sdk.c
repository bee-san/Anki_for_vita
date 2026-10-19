/* Host-only SDK for the app's tests (sdk.h): everything but SceIo (sdk_io.c). Threads are POSIX
 * threads, so a sync's worker runs beside the frames a test draws, as on the Vita. */
#include "sdk.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

AfvTestSdk afv_test_sdk;
AfvTestFrame afv_test_frame;
void (*afv_test_vblank_hook)(void);
static AfvTestFrame drawing;
static pthread_mutex_t sdk_lock = PTHREAD_MUTEX_INITIALIZER;

void afv_test_sdk_reset(void)
{
    memset(&afv_test_sdk, 0, sizeof(afv_test_sdk));
    memset(&afv_test_frame, 0, sizeof(afv_test_frame));
    memset(&drawing, 0, sizeof(drawing));
    afv_test_sdk.ly = 128;
    afv_test_sdk.button_assign = 1;
    afv_test_sdk.utc = 1792400000; /* 2026-10-19 08:53:20 UTC */
    afv_test_sdk.exited = -1;
    afv_test_sdk.free_user = 200 * 1024 * 1024; /* (test values, not a console's) */
    afv_test_sdk.free_cdram = 100 * 1024 * 1024;
    afv_test_sdk.free_phycont = 20 * 1024 * 1024;
    afv_test_vblank_hook = NULL;
}

/* ---------------- the clock ---------------- */

uint64_t sceKernelGetProcessTimeWide(void) { return afv_test_sdk.now_us; }

int sceRtcGetCurrentTick(SceRtcTick *tick)
{
    tick->tick = 62135596800000000ull + (uint64_t)afv_test_sdk.utc * 1000000ull;
    return 0;
}

int sceRtcGetCurrentClockLocalTime(SceDateTime *d)
{
    time_t t = (time_t)(afv_test_sdk.utc + afv_test_sdk.local_offset_s);
    struct tm tm;
    gmtime_r(&t, &tm);
    d->year = (unsigned short)(tm.tm_year + 1900);
    d->month = (unsigned short)(tm.tm_mon + 1);
    d->day = (unsigned short)tm.tm_mday;
    d->hour = (unsigned short)tm.tm_hour;
    d->minute = (unsigned short)tm.tm_min;
    d->second = (unsigned short)tm.tm_sec;
    d->microsecond = 0;
    return 0;
}

/* ---------------- the process ---------------- */

int sceKernelPowerTick(int type)
{
    (void)type;
    afv_test_sdk.power_ticks++;
    return 0;
}

int sceKernelExitProcess(int status)
{
    afv_test_sdk.exited = 1;
    afv_test_sdk.exit_status = status;
    return 0;
}

int sceRegMgrGetKeyInt(const char *category, const char *name, int *buf)
{
    (void)category;
    (void)name;
    *buf = afv_test_sdk.button_assign;
    return 0;
}

/* ---------------- threads and mutexes ---------------- */

typedef struct {
    int used, started, joined;
    SceKernelThreadEntry entry;
    pthread_t t;
} Thread;
static Thread threads[8];
static pthread_mutex_t mutexes[8];
static int mutex_used[8];

static void *thread_main(void *p)
{
    Thread *t = (Thread *)p;
    t->entry(0, NULL);
    return NULL;
}

SceUID sceKernelCreateThread(const char *name, SceKernelThreadEntry entry, int priority, SceSize stack, SceUInt attr,
                             int cpu_affinity, const void *option)
{
    (void)attr;
    (void)option;
    if (afv_test_sdk.thread_fail_create)
        return (int)AFV_TEST_KERNEL_ERROR;
    for (int i = 0; i < 8; i++)
        if (!threads[i].used) {
            memset(&threads[i], 0, sizeof(threads[i]));
            threads[i].used = 1;
            threads[i].entry = entry;
            afv_test_sdk.threads_created++;
            afv_test_sdk.threads_alive++;
            afv_test_sdk.last_stack = stack;
            afv_test_sdk.last_priority = priority;
            afv_test_sdk.last_affinity = cpu_affinity;
            snprintf(afv_test_sdk.last_thread_name, sizeof(afv_test_sdk.last_thread_name), "%s", name);
            return 0x40010000 + i;
        }
    return (int)AFV_TEST_KERNEL_ERROR;
}

static Thread *thread_of(SceUID uid)
{
    int i = uid - 0x40010000;
    return i >= 0 && i < 8 && threads[i].used ? &threads[i] : NULL;
}

int sceKernelStartThread(SceUID thid, SceSize args, void *argp)
{
    Thread *t = thread_of(thid);
    (void)args;
    (void)argp;
    if (!t || t->started)
        return (int)AFV_TEST_KERNEL_ERROR;
    if (afv_test_sdk.thread_fail_start)
        return (int)AFV_TEST_KERNEL_ERROR;
    if (pthread_create(&t->t, NULL, thread_main, t))
        return (int)AFV_TEST_KERNEL_ERROR;
    t->started = 1;
    afv_test_sdk.threads_started++;
    return 0;
}

int sceKernelWaitThreadEnd(SceUID thid, int *status, SceUInt *timeout)
{
    Thread *t = thread_of(thid);
    (void)timeout;
    if (!t || !t->started || t->joined)
        return (int)AFV_TEST_KERNEL_ERROR;
    pthread_join(t->t, NULL);
    t->joined = 1;
    afv_test_sdk.threads_joined++;
    if (status)
        *status = 0;
    return 0;
}

int sceKernelDeleteThread(SceUID thid)
{
    Thread *t = thread_of(thid);
    if (!t || (t->started && !t->joined)) /* the app never deletes a running thread */
        return (int)AFV_TEST_KERNEL_ERROR;
    t->used = 0;
    afv_test_sdk.threads_deleted++;
    afv_test_sdk.threads_alive--;
    return 0;
}

int sceKernelDelayThread(SceUInt delay_us)
{
    usleep(delay_us);
    return 0;
}

SceUID sceKernelCreateMutex(const char *name, SceUInt attr, int count, void *option)
{
    (void)name;
    (void)attr;
    (void)count;
    (void)option;
    for (int i = 0; i < 8; i++)
        if (!mutex_used[i]) {
            pthread_mutex_init(&mutexes[i], NULL);
            mutex_used[i] = 1;
            return 0x40020000 + i;
        }
    return (int)AFV_TEST_KERNEL_ERROR;
}

int sceKernelLockMutex(SceUID uid, int count, unsigned int *timeout)
{
    int i = uid - 0x40020000;
    (void)count;
    (void)timeout;
    if (i < 0 || i >= 8 || !mutex_used[i])
        return (int)AFV_TEST_KERNEL_ERROR;
    pthread_mutex_lock(&mutexes[i]);
    return 0;
}

int sceKernelUnlockMutex(SceUID uid, int count)
{
    int i = uid - 0x40020000;
    (void)count;
    if (i < 0 || i >= 8 || !mutex_used[i])
        return (int)AFV_TEST_KERNEL_ERROR;
    pthread_mutex_unlock(&mutexes[i]);
    return 0;
}

int sceKernelDeleteMutex(SceUID uid)
{
    int i = uid - 0x40020000;
    if (i < 0 || i >= 8 || !mutex_used[i])
        return (int)AFV_TEST_KERNEL_ERROR;
    pthread_mutex_destroy(&mutexes[i]);
    mutex_used[i] = 0;
    return 0;
}

/* ---------------- memory blocks ---------------- */

static void *blocks[8];

SceUID sceKernelAllocMemBlock(const char *name, int type, SceSize size, void *opt)
{
    (void)name;
    (void)opt;
    afv_test_sdk.last_block_size = size;
    afv_test_sdk.last_block_type = type;
    if (size % 4096 || !size) { /* USER_RW: whole 4 KiB pages */
        afv_test_sdk.block_misaligned++;
        return (int)AFV_TEST_KERNEL_ERROR;
    }
    if (afv_test_sdk.block_refuse)
        return (int)AFV_TEST_NO_MEMORY;
    for (int i = 0; i < 8; i++)
        if (!blocks[i]) {
            if (!(blocks[i] = calloc(1, size)))
                return (int)AFV_TEST_NO_MEMORY;
            afv_test_sdk.blocks_allocated++;
            afv_test_sdk.blocks_alive++;
            return 0x40030000 + i;
        }
    return (int)AFV_TEST_NO_MEMORY;
}

int sceKernelGetMemBlockBase(SceUID uid, void **base)
{
    int i = uid - 0x40030000;
    if (i < 0 || i >= 8 || !blocks[i])
        return (int)AFV_TEST_KERNEL_ERROR;
    *base = blocks[i];
    return 0;
}

int sceKernelFreeMemBlock(SceUID uid)
{
    int i = uid - 0x40030000;
    if (i < 0 || i >= 8 || !blocks[i])
        return (int)AFV_TEST_KERNEL_ERROR;
    free(blocks[i]);
    blocks[i] = NULL;
    afv_test_sdk.blocks_freed++;
    afv_test_sdk.blocks_alive--;
    return 0;
}

int sceKernelGetFreeMemorySize(SceKernelFreeMemorySizeInfo *info)
{
    if (!info || info->size != (int)sizeof(*info))
        return (int)0x80020001; /* (an invalid argument) */
    if (afv_test_sdk.free_rc < 0)
        return afv_test_sdk.free_rc;
    info->size_user = afv_test_sdk.free_user;
    info->size_cdram = afv_test_sdk.free_cdram;
    info->size_phycont = afv_test_sdk.free_phycont;
    return 0;
}

/* ---------------- the PS button lock ---------------- */

int sceShellUtilInitEvents(int unk)
{
    (void)unk;
    afv_test_sdk.shell_init_events++;
    return 0;
}

int sceShellUtilLock(int type)
{
    pthread_mutex_lock(&sdk_lock);
    afv_test_sdk.lock_calls++;
    if (!afv_test_sdk.lock_fail)
        afv_test_sdk.shell_locked |= type;
    pthread_mutex_unlock(&sdk_lock);
    return afv_test_sdk.lock_fail ? (int)AFV_TEST_KERNEL_ERROR : 0;
}

int sceShellUtilUnlock(int type)
{
    pthread_mutex_lock(&sdk_lock);
    afv_test_sdk.unlock_calls++;
    afv_test_sdk.shell_locked &= ~type;
    pthread_mutex_unlock(&sdk_lock);
    return 0;
}

/* ---------------- input ---------------- */

int sceCtrlSetSamplingMode(int mode)
{
    (void)mode;
    return 0;
}

int sceCtrlPeekBufferPositive(int port, SceCtrlData *pad, int count)
{
    (void)port;
    (void)count;
    memset(pad, 0, sizeof(*pad));
    pad->buttons = afv_test_sdk.buttons;
    pad->lx = pad->rx = pad->ry = 128;
    pad->ly = afv_test_sdk.ly;
    return 1;
}

int sceTouchSetSamplingState(int port, int state)
{
    (void)port;
    (void)state;
    return 0;
}

int sceTouchPeek(int port, SceTouchData *data, int count)
{
    (void)port;
    (void)count;
    memset(data, 0, sizeof(*data));
    if (afv_test_sdk.touch) {
        data->reportNum = 1;
        data->report[0].x = (uint16_t)(afv_test_sdk.touch_x * 2);
        data->report[0].y = (uint16_t)(afv_test_sdk.touch_y * 2);
    }
    return 1;
}

int sceDisplayWaitVblankStart(void)
{
    afv_test_sdk.vblanks++;
    if (afv_test_vblank_hook)
        afv_test_vblank_hook();
    return 0;
}

/* ---------------- the keyboard ---------------- */

typedef struct { int button, init_rc; char text[1024]; } Reply;
static Reply replies[64];
static int reply_count, reply_next, polls;
static uint16_t *input;
static AfvTestImeCall *current;

void afv_test_ime_reply(int button, const char *text, int init_rc)
{
    if (reply_count < (int)(sizeof(replies) / sizeof(replies[0]))) {
        replies[reply_count].button = button;
        replies[reply_count].init_rc = init_rc;
        snprintf(replies[reply_count].text, sizeof(replies[reply_count].text), "%s", text ? text : "");
        reply_count++;
    }
}

int afv_test_ime_replies_left(void) { return reply_count - reply_next; }

static void utf16_to_utf8(const uint16_t *u, char *out, size_t cap)
{
    size_t n = 0;
    for (; u && *u && n + 4 < cap; u++) {
        uint32_t c = *u;
        if (c >= 0xD800 && c <= 0xDBFF && u[1] >= 0xDC00 && u[1] <= 0xDFFF) {
            c = 0x10000 + ((c - 0xD800) << 10) + (uint32_t)(u[1] - 0xDC00);
            u++;
        }
        if (c < 0x80)
            out[n++] = (char)c;
        else if (c < 0x800) {
            out[n++] = (char)(0xC0 | c >> 6);
            out[n++] = (char)(0x80 | (c & 63));
        } else if (c < 0x10000) {
            out[n++] = (char)(0xE0 | c >> 12);
            out[n++] = (char)(0x80 | ((c >> 6) & 63));
            out[n++] = (char)(0x80 | (c & 63));
        } else {
            out[n++] = (char)(0xF0 | c >> 18);
            out[n++] = (char)(0x80 | ((c >> 12) & 63));
            out[n++] = (char)(0x80 | ((c >> 6) & 63));
            out[n++] = (char)(0x80 | (c & 63));
        }
    }
    out[n] = '\0';
}

/* The UTF-8 reply into the keyboard's UTF-16 buffer, at most max units. */
static void utf8_to_utf16(const char *s, uint16_t *out, uint32_t max)
{
    uint32_t n = 0;
    const unsigned char *p = (const unsigned char *)s;
    while (*p && n < max) {
        uint32_t c;
        if (*p < 0x80)
            c = *p++;
        else if ((*p & 0xE0) == 0xC0 && p[1]) {
            c = (uint32_t)(*p & 31) << 6 | (p[1] & 63);
            p += 2;
        } else if ((*p & 0xF0) == 0xE0 && p[1] && p[2]) {
            c = (uint32_t)(*p & 15) << 12 | (uint32_t)(p[1] & 63) << 6 | (p[2] & 63);
            p += 3;
        } else if (p[1] && p[2] && p[3]) {
            c = (uint32_t)(*p & 7) << 18 | (uint32_t)(p[1] & 63) << 12 | (uint32_t)(p[2] & 63) << 6 | (p[3] & 63);
            p += 4;
        } else
            break;
        if (c >= 0x10000) {
            if (n + 2 > max)
                break;
            c -= 0x10000;
            out[n++] = (uint16_t)(0xD800 + (c >> 10));
            out[n++] = (uint16_t)(0xDC00 + (c & 1023));
        } else
            out[n++] = (uint16_t)c;
    }
    out[n] = 0;
}

int sceImeDialogInit(const SceImeDialogParam *p)
{
    const Reply *r = reply_next < reply_count ? &replies[reply_next] : NULL;
    AfvTestImeCall *c = afv_test_sdk.ime_calls < 24 ? &afv_test_sdk.ime[afv_test_sdk.ime_calls] : NULL;
    afv_test_sdk.ime_calls++;
    if (c) {
        memset(c, 0, sizeof(*c));
        c->type = p->type;
        c->option = p->option;
        c->textbox = p->textBoxMode;
        c->max = p->maxTextLength;
        utf16_to_utf8(p->title, c->title, sizeof(c->title));
        utf16_to_utf8(p->initialText, c->initial, sizeof(c->initial));
    }
    current = c;
    if (r && r->init_rc < 0) {
        reply_next++;
        return r->init_rc;
    }
    input = p->inputTextBuffer;
    polls = 0;
    return 0;
}

SceCommonDialogStatus sceImeDialogGetStatus(void)
{
    return polls++ ? SCE_COMMON_DIALOG_STATUS_FINISHED : SCE_COMMON_DIALOG_STATUS_RUNNING;
}

int sceImeDialogGetResult(SceImeDialogResult *r)
{
    const Reply *reply = reply_next < reply_count ? &replies[reply_next++] : NULL;
    memset(r, 0, sizeof(*r));
    r->button = reply ? reply->button : SCE_IME_DIALOG_BUTTON_CLOSE;
    if (reply && reply->button == SCE_IME_DIALOG_BUTTON_ENTER && input)
        utf8_to_utf16(reply->text, input, current ? current->max : 64);
    return 0;
}

int sceImeDialogTerm(void)
{
    afv_test_sdk.ime_terms++;
    if (current && input) {
        int wiped = 1;
        for (uint32_t i = 0; i <= current->max; i++)
            wiped &= input[i] == 0;
        current->input_wiped_at_term = wiped;
    }
    input = NULL;
    return 0;
}

int sceSysmoduleIsLoaded(unsigned short id)
{
    (void)id;
    return -1;
}

int sceSysmoduleLoadModule(unsigned short id)
{
    (void)id;
    afv_test_sdk.ime_module_loads++;
    return 0;
}

int sceSysmoduleUnloadModule(unsigned short id)
{
    (void)id;
    afv_test_sdk.ime_module_unloads++;
    return 0;
}

/* ---------------- libvita2d ---------------- */

static int font_dummy, clipping, clip_top, clip_bottom;

int vita2d_init(void)
{
    afv_test_sdk.vita2d_inits++;
    return 0;
}
int vita2d_fini(void)
{
    afv_test_sdk.vita2d_finis++;
    return 0;
}
void vita2d_set_clear_color(unsigned int color) { (void)color; }
void vita2d_start_drawing(void) { memset(&drawing, 0, sizeof(drawing)); }
void vita2d_end_drawing(void)
{
    afv_test_frame = drawing;
    afv_test_sdk.frames++;
}
int vita2d_common_dialog_update(void)
{
    afv_test_sdk.dialog_updates++;
    return 0;
}
void vita2d_swap_buffers(void) {}
void vita2d_clear_screen(void) {}
void vita2d_wait_rendering_done(void) { afv_test_sdk.rendering_waits++; }
void vita2d_enable_clipping(void) { clipping = 1; }
void vita2d_disable_clipping(void) { clipping = 0; }
void vita2d_set_clip_rectangle(int x_min, int y_min, int x_max, int y_max)
{
    (void)x_min;
    (void)x_max;
    clip_top = y_min;
    clip_bottom = y_max;
}
void vita2d_draw_rectangle(float x, float y, float w, float h, unsigned int color)
{
    if (drawing.rects < (int)(sizeof(drawing.rect) / sizeof(drawing.rect[0])))
        drawing.rect[drawing.rects++] = (AfvTestRect){(int)x, (int)y, (int)w, (int)h, color};
}
vita2d_pvf *vita2d_load_default_pvf(void)
{
    if (afv_test_sdk.font_fails)
        return NULL;
    afv_test_sdk.fonts_loaded++;
    return (vita2d_pvf *)&font_dummy;
}
void vita2d_free_pvf(vita2d_pvf *font)
{
    (void)font;
    afv_test_sdk.fonts_freed++;
}
int vita2d_pvf_text_width(vita2d_pvf *font, float scale, const char *text)
{
    int units = 0;
    (void)font;
    for (const unsigned char *p = (const unsigned char *)text; *p; p++)
        if (*p < 0x80)
            units += 10;
        else if ((*p & 0xC0) != 0x80)
            units += 18;
    return (int)(units * scale + 0.5f);
}
int vita2d_pvf_draw_text(vita2d_pvf *font, int x, int y, unsigned int color, float scale, const char *text)
{
    (void)font;
    if (drawing.texts < (int)(sizeof(drawing.text) / sizeof(drawing.text[0]))) {
        AfvTestText *t = &drawing.text[drawing.texts++];
        t->x = x;
        t->y = y;
        t->color = color;
        t->px = scale * 18.0f;
        t->clipped = clipping;
        t->clip_top = clip_top;
        t->clip_bottom = clip_bottom;
        snprintf(t->s, sizeof(t->s), "%s", text);
    }
    return 0;
}
