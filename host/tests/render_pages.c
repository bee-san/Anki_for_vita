/* The app's screens as the host draws them (not a test): drives src/app with the scripted SDK and the
 * fake engine into each page and question, and writes each frame's recorded drawing calls (rectangles,
 * texts with their sizes and colours) as one JSON line to stdout, for tools/render_frames.py to draw
 * with a desktop font. The pictures show the layout, not the console: the Vita's PVF font, its widths
 * and its rendering differ.
 *
 *   build/app-host/afv-render-pages DIR > frames.jsonl     (DIR: an empty directory, the memory card) */
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "account.h"
#include "app.h"
#include "fake_engine.h"
#include "job.h"
#include "paths.h"
#include "sdk.h"

static void json_text(const char *s)
{
    putchar('"');
    for (; *s; s++) {
        if (*s == '"' || *s == '\\')
            printf("\\%c", *s);
        else if ((unsigned char)*s < 0x20)
            printf("\\u%04x", *s);
        else
            putchar(*s);
    }
    putchar('"');
}

static void dump(const char *name)
{
    printf("{\"name\":");
    json_text(name);
    printf(",\"rects\":[");
    for (int i = 0; i < afv_test_frame.rects; i++) {
        const AfvTestRect *r = &afv_test_frame.rect[i];
        printf("%s[%d,%d,%d,%d,%u]", i ? "," : "", r->x, r->y, r->w, r->h, r->color);
    }
    printf("],\"texts\":[");
    for (int i = 0; i < afv_test_frame.texts; i++) {
        const AfvTestText *t = &afv_test_frame.text[i];
        printf("%s[%d,%d,%u,%.1f,%d,%d,%d,", i ? "," : "", t->x, t->y, t->color, t->px, t->clipped, t->clip_top,
               t->clip_bottom);
        json_text(t->s);
        putchar(']');
    }
    printf("]}\n");
}

static void frame(void)
{
    afv_test_sdk.now_us += 16667;
    afv_app_frame();
}
static void press(unsigned b)
{
    afv_test_sdk.buttons = b;
    frame();
    afv_test_sdk.buttons = 0;
    frame();
}
static void idle(void)
{
    for (int i = 0; i < 5000 && afv_job_busy(); i++) {
        frame();
        usleep(1000);
    }
    frame();
}
static void gate(void)
{
    for (int i = 0; i < 5000 && !afv_fake_at_gate(); i++)
        usleep(1000);
    frame();
}

int main(int argc, char **argv)
{
    AfvPlatform p;
    AfvFakeStep full = {0}, gated = {0}, synced = {0};
    if (argc != 2 || chdir(argv[1]) < 0)
        return 2;
    mkdir("ux0:data", 0777);
    mkdir(AFV_APP_ROOT, 0777);
    afv_test_io_reset();
    afv_test_sdk_reset();
    afv_fake_reset();
    memset(&p, 0, sizeof(p));
    p.root = AFV_APP_ROOT;
    if (afv_app_init(&p) < 0)
        return 1;
    frame();
    dump("Account, signed out");
    press(SCE_CTRL_CROSS);
    dump("Sign in: the server question");
    /* one's own server with a CA file there: the trust question after the address */
    afv_fake_roots_file(1);
    afv_test_ime_reply(SCE_IME_DIALOG_BUTTON_ENTER, "https://anki.example.net:27701", 0);
    press(SCE_CTRL_RIGHT);
    press(SCE_CTRL_CROSS);
    dump("Sign in: the CA question");
    press(SCE_CTRL_CIRCLE);
    memset(&afv_fake_roots, 0, sizeof(afv_fake_roots));
    afv_app_quit();
    /* signed in to one's own server, two notes waiting, an extra CA */
    afv_account_save("https://anki.example.net:27701/", "learner@example.com", AFV_FAKE_HKEY, 1792400000);
    {
        FILE *f;
        mkdir(AFV_APP_INBOX, 0777);
        mkdir(AFV_APP_INBOX "/rubi", 0777);
        mkdir(AFV_APP_OUTBOX, 0777);
        mkdir(AFV_APP_OUTBOX "/rubi", 0777);
        if ((f = fopen(AFV_APP_INBOX "/rubi/n1.json", "wb")))
            fclose(f);
        if ((f = fopen(AFV_APP_INBOX "/rubi/n2.json", "wb")))
            fclose(f);
        if ((f = fopen(AFV_APP_OUTBOX "/rubi/n0.json", "wb"))) {
            fputs("{\"v\":1,\"status\":\"added\",\"synced\":true}", f);
            fclose(f);
        }
    }
    afv_test_sdk_reset();
    afv_fake_reset();
    afv_fake_roots_file(1); /* the CA trusted for this server (the engine's pin) */
    snprintf(afv_fake_pin, sizeof(afv_fake_pin), "%s", afv_fake_roots.file_sha256);
    afv_app_init(&p);
    frame();
    dump("Sync, signed in");
    gated.gate = 1;
    gated.steps = 1;
    gated.step[0].stage = AFV_SYNC_STAGE_DOWNLOAD;
    gated.step[0].done = 1258291;
    gated.step[0].total = 5 * 1048576;
    afv_fake_script(&gated);
    press(SCE_CTRL_CROSS);
    gate();
    dump("Sync, downloading");
    press(SCE_CTRL_CIRCLE);
    idle();
    full.outcome = AFV_SYNC_FULL_REQUIRED;
    full.upload_ok = full.download_ok = 1;
    afv_fake_script(&full);
    press(SCE_CTRL_CROSS);
    idle();
    dump("The full-sync question");
    press(SCE_CTRL_RIGHT);
    press(SCE_CTRL_CROSS);
    dump("Upload's confirmation");
    press(SCE_CTRL_CROSS);
    synced.outcome = AFV_SYNC_SYNCED;
    synced.message = "Synced with anki.example.net.";
    synced.added = 2;
    synced.duplicate = 1;
    afv_fake_script(&synced);
    press(SCE_CTRL_CROSS);
    idle();
    dump("Sync, synced");
    press(SCE_CTRL_SELECT); /* Inbox */
    idle();
    dump("Inbox");
    press(SCE_CTRL_SELECT);
    dump("About");
    press(SCE_CTRL_SELECT);
    dump("Account, signed in");
    afv_fake_roots_file(2); /* the file changed since */
    press(SCE_CTRL_START);
    dump("Account, the CA file changed");
    press(SCE_CTRL_TRIANGLE);
    dump("The changed CA file's question");
    afv_app_quit();
    return 0;
}
