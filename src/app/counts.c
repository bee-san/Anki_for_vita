#include "counts.h"

#include <psp2/io/dirent.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/threadmgr.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "applog.h"
#include "errors.h"
#include "json.h"
#include "paths.h"

#define MISSING ((int)0x80010002u) /* ENOENT */

int afv_counts_valid_client(const char *s)
{
    size_t n = 0;
    for (; s[n]; n++)
        if (!((s[n] >= 'a' && s[n] <= 'z') || (s[n] >= '0' && s[n] <= '9') || s[n] == '_' || s[n] == '-'))
            return 0;
    return n >= 1 && n <= AFV_COUNTS_CLIENT_MAX;
}

int afv_counts_note_file(const char *s, int *len)
{
    size_t n = strlen(s), k;
    if (n < 6 || strcmp(s + n - 5, ".json"))
        return 0;
    n -= 5;
    if (n < 1 || n > AFV_COUNTS_ID_MAX)
        return 0;
    for (k = 0; k < n; k++) /* lower case only (docs/interface.md: names differing in case may be one file) */
        if (!((s[k] >= 'a' && s[k] <= 'z') || (s[k] >= '0' && s[k] <= '9') || s[k] == '_' || s[k] == '-'))
            return 0;
    if (len)
        *len = (int)n;
    return 1;
}

static int is_dir(const char *path)
{
    SceIoStat st;
    memset(&st, 0, sizeof(st));
    return sceIoGetstat(path, &st) >= 0 && SCE_S_ISDIR(st.st_mode);
}

/* Each entry of dir to fn (it returns < 0 to stop): 0, a directory that is not there included, or
 * AFV_E_SYNC_LOCAL (logged, with the directory's place in the interface, never a client's file). */
static int list(const char *dir, const char *what, int (*fn)(void *ctx, const SceIoDirent *e), void *ctx, int *budget)
{
    SceIoDirent ent;
    SceUID d;
    int rc = 0, k;
    if (!is_dir(dir))
        return 0;
    if ((d = sceIoDopen(dir)) < 0) {
        afv_log("inbox: %s cannot be listed: 0x%08X", what, (unsigned)d);
        return AFV_E_SYNC_LOCAL;
    }
    for (;;) {
        memset(&ent, 0, sizeof(ent));
        if ((k = sceIoDread(d, &ent)) <= 0) {
            if (k < 0) {
                afv_log("inbox: %s cannot be read: 0x%08X", what, (unsigned)k);
                rc = AFV_E_SYNC_LOCAL;
            }
            break;
        }
        if (budget && --*budget < 0) {
            rc = 1; /* the scan's limit */
            break;
        }
        if (fn(ctx, &ent) < 0)
            break;
    }
    sceIoDclose(d);
    return rc;
}

/* ---------------- notes waiting (a listing) ---------------- */

typedef struct {
    int n, budget, rc;
} Pending;

static int pending_note(void *ctx, const SceIoDirent *e)
{
    Pending *p = (Pending *)ctx;
    p->n += SCE_S_ISREG(e->d_stat.st_mode) && afv_counts_note_file(e->d_name, NULL);
    return 0;
}

static int pending_client(void *ctx, const SceIoDirent *e)
{
    Pending *p = (Pending *)ctx;
    char dir[600];
    int rc;
    if (!SCE_S_ISDIR(e->d_stat.st_mode) || !afv_counts_valid_client(e->d_name))
        return 0;
    snprintf(dir, sizeof(dir), "%s/%s", AFV_APP_INBOX, e->d_name);
    rc = list(dir, "a client's inbox", pending_note, p, &p->budget);
    if (rc < 0)
        p->rc = rc;
    return rc ? -1 : 0;
}

int afv_counts_waiting(void)
{
    Pending p = {0, AFV_COUNTS_SCAN_MAX, 0};
    int rc = list(AFV_APP_INBOX, "the inbox", pending_client, &p, &p.budget);
    if (rc < 0 || p.rc < 0)
        return AFV_E_SYNC_LOCAL;
    return p.n;
}

/* ---------------- the counts ---------------- */

typedef struct {
    AfvCounts *out;
    int (*stopped)(void *ud);
    void (*progress)(void *ud, int files);
    void *ud;
    int budget;
    AfvCountsClient *client;
    unsigned char work[AFV_COUNTS_RESULT_MAX * 3 + 1024] __attribute__((aligned(8)));
    char text[AFV_COUNTS_RESULT_MAX + 1];
    char note[AFV_COUNTS_NOTE_MAX + 1]; /* an inbox note, read to find its "v" */
} Count;

static int stop_now(Count *c)
{
    return c->stopped && c->stopped(c->ud);
}

/* A client seen in the inbox or the outbox: its slot (kept sorted by name), or NULL past the limit. */
static void add_client(AfvCounts *out, const char *name)
{
    int at = 0;
    for (; at < out->clients; at++) {
        int cmp = strcmp(out->c[at].name, name);
        if (!cmp)
            return;
        if (cmp > 0)
            break;
    }
    if (out->clients == AFV_COUNTS_CLIENTS) {
        if (at == AFV_COUNTS_CLIENTS) {
            out->more_clients++;
            return;
        }
        out->more_clients++; /* the last one leaves to make room */
        out->clients--;
    }
    memmove(&out->c[at + 1], &out->c[at], sizeof(out->c[0]) * (size_t)(out->clients - at));
    memset(&out->c[at], 0, sizeof(out->c[at]));
    snprintf(out->c[at].name, sizeof(out->c[at].name), "%.32s", name);
    out->clients++;
}

static int client_seen(void *ctx, const SceIoDirent *e)
{
    Count *c = (Count *)ctx;
    if (SCE_S_ISDIR(e->d_stat.st_mode) && afv_counts_valid_client(e->d_name))
        add_client(c->out, e->d_name);
    return 0;
}

static void counted(Count *c)
{
    c->out->files++;
    if (c->progress && c->out->files % 16 == 0)
        c->progress(c->ud, c->out->files);
}

/* path opened for reading; when neither it nor its .old copy is there, looked for again 3 times, 100 ms
 * apart (docs/interface.md, "Readers": a reader can fall between a writer's renames). < 0: not there. */
static SceUID open_result(const char *path)
{
    char old[620];
    snprintf(old, sizeof(old), "%s.old", path);
    for (int tries = 0;; tries++) {
        SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
        if (fd >= 0 || fd != MISSING)
            return fd;
        if ((fd = sceIoOpen(old, SCE_O_RDONLY, 0)) >= 0 || fd != MISSING)
            return fd;
        if (tries == 3)
            return MISSING;
        sceKernelDelayThread(100 * 1000);
    }
}

/* A result file's status into the client's counts. */
static void classify(Count *c, const char *path)
{
    AfvArena w;
    AfvJson j;
    SceUID fd = open_result(path);
    int n = 0, k, synced = 0, st, sy;
    char *status;
    if (fd == MISSING) /* gone: the client removed a final result */
        return;
    if (fd < 0) {
        c->client->unreadable++;
        return;
    }
    while (n < AFV_COUNTS_RESULT_MAX + 1 && (k = sceIoRead(fd, c->text + n, (SceSize)(AFV_COUNTS_RESULT_MAX + 1 - n))) > 0)
        n += k;
    sceIoClose(fd);
    if (n <= 0 || n > AFV_COUNTS_RESULT_MAX) {
        c->client->unreadable++;
        return;
    }
    c->text[n] = '\0';
    afv_arena_init(&w, c->work, sizeof(c->work));
    if (afv_json_parse(&w, c->text, (size_t)n, &j) < 0 || j.t[0].type != JSMN_OBJECT ||
        (st = afv_json_obj_get(&j, 0, "status")) < 0 || !afv_json_is_type(&j, st, JSMN_STRING) ||
        !(status = afv_json_str(&w, &j, st))) {
        c->client->unreadable++;
        return;
    }
    sy = afv_json_obj_get(&j, 0, "synced");
    if (sy >= 0 && afv_json_bool(&j, sy, &synced) < 0)
        synced = 0;
    if (!strcmp(status, "added") || !strcmp(status, "exists")) {
        if (synced)
            c->client->added++;
        else
            c->client->unsynced++;
    } else if (!strcmp(status, "duplicate"))
        c->client->duplicate++;
    else if (!strcmp(status, "rejected"))
        c->client->rejected++;
    else
        c->client->unreadable++;
}

/* 1: path is there (a getstat that fails otherwise than "missing" counts as there: it is not waiting). */
static int there(const char *path)
{
    SceIoStat st;
    memset(&st, 0, sizeof(st));
    return sceIoGetstat(path, &st) != MISSING;
}

/* A result: <id>.json, or <id>.json.old alone (docs/interface.md: a writer stopped between its two
 * renames leaves the previous version so; a reader reads it). */
static int result_file(void *ctx, const SceIoDirent *e)
{
    Count *c = (Count *)ctx;
    char path[600], name[AFV_COUNTS_ID_MAX + 8];
    size_t n = strlen(e->d_name);
    if (stop_now(c))
        return -1;
    counted(c);
    if (!SCE_S_ISREG(e->d_stat.st_mode))
        return 0;
    if (n > 4 && n - 4 <= AFV_COUNTS_ID_MAX + 5 && !strcmp(e->d_name + n - 4, ".old")) {
        memcpy(name, e->d_name, n - 4);
        name[n - 4] = '\0';
        if (!afv_counts_note_file(name, NULL))
            return 0;
        snprintf(path, sizeof(path), "%s/%s/%s", AFV_APP_OUTBOX, c->client->name, name);
        if (there(path)) /* the new one is there too: it counts */
            return 0;
    } else if (!afv_counts_note_file(e->d_name, NULL))
        return 0;
    snprintf(path, sizeof(path), "%s/%s/%s", AFV_APP_OUTBOX, c->client->name, e->d_name);
    classify(c, path);
    return 0;
}

/* The top-level "v" of the JSON object in s (n bytes): 1 and *v when it is there as an integer, 0 when
 * the object has no "v" or the text is not an object. A skim, not a parse: strings (with their
 * escapes) and nested values are skipped by their depth, with no recursion and no allocation; the
 * engine checks the rest when it takes the note. */
static int top_level_v(const char *s, size_t n, long *v)
{
    size_t i = 0;
    int depth = 0, expect_key = 0, key_is_v = 0;
#define WS(ch) ((ch) == ' ' || (ch) == '\t' || (ch) == '\n' || (ch) == '\r')
    while (i < n && WS(s[i]))
        i++;
    if (i >= n || s[i] != '{')
        return 0;
    depth = 1;
    expect_key = 1;
    i++;
    while (i < n) {
        char ch = s[i];
        if (WS(ch) || (depth == 1 && ch == ',')) {
            if (ch == ',' && depth == 1)
                expect_key = 1;
            i++;
            continue;
        }
        if (ch == '"') { /* a string: a key at depth 1 when one is expected, else skipped */
            size_t start = ++i;
            while (i < n && s[i] != '"')
                i += s[i] == '\\' ? 2 : 1;
            if (i >= n)
                return 0;
            if (depth == 1 && expect_key) {
                key_is_v = i - start == 1 && s[start] == 'v';
                expect_key = 0;
            }
            i++;
            continue;
        }
        if (depth == 1 && ch == ':') {
            i++;
            while (i < n && WS(s[i]))
                i++;
            if (key_is_v && i < n && (s[i] == '-' || (s[i] >= '0' && s[i] <= '9'))) {
                long value = 0;
                int neg = s[i] == '-';
                if (neg)
                    i++;
                if (i >= n || s[i] < '0' || s[i] > '9')
                    return 0;
                while (i < n && s[i] >= '0' && s[i] <= '9' && value < 100000000)
                    value = value * 10 + (s[i++] - '0');
                if (i < n && (s[i] == '.' || s[i] == 'e' || s[i] == 'E'))
                    return 0; /* not an integer */
                *v = neg ? -value : value;
                return 1;
            }
            key_is_v = 0;
            continue;
        }
        if (ch == '{' || ch == '[')
            depth++;
        else if (ch == '}' || ch == ']') {
            if (--depth == 0)
                return 0; /* the object's end: no "v" */
        }
        i++;
    }
    return 0;
#undef WS
}

/* An inbox note with no result: unknown when its "v" is an integer other than 1, else waiting (a
 * note the engine cannot take gets its "rejected" result at the next sync). */
static void waiting_or_unknown(Count *c, const char *path)
{
    SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    int n = 0, k;
    long v = 0;
    if (fd < 0) {
        c->client->waiting++;
        return;
    }
    while (n < AFV_COUNTS_NOTE_MAX + 1 && (k = sceIoRead(fd, c->note + n, (SceSize)(AFV_COUNTS_NOTE_MAX + 1 - n))) > 0)
        n += k;
    sceIoClose(fd);
    if (n > 0 && n <= AFV_COUNTS_NOTE_MAX && top_level_v(c->note, (size_t)n, &v) && v != 1)
        c->client->unknown++;
    else
        c->client->waiting++;
}

static int note_file(void *ctx, const SceIoDirent *e)
{
    Count *c = (Count *)ctx;
    char path[600];
    SceIoStat st;
    int rc;
    if (stop_now(c))
        return -1;
    counted(c);
    if (!SCE_S_ISREG(e->d_stat.st_mode) || !afv_counts_note_file(e->d_name, NULL))
        return 0;
    /* a note with a result is counted by its result (an added one not on the server yet keeps its file) */
    snprintf(path, sizeof(path), "%s/%s/%s", AFV_APP_OUTBOX, c->client->name, e->d_name);
    memset(&st, 0, sizeof(st));
    rc = sceIoGetstat(path, &st);
    if (rc == MISSING) {
        snprintf(path, sizeof(path), "%s/%s/%s.old", AFV_APP_OUTBOX, c->client->name, e->d_name);
        rc = sceIoGetstat(path, &st);
    }
    if (rc == MISSING) {
        snprintf(path, sizeof(path), "%s/%s/%s", AFV_APP_INBOX, c->client->name, e->d_name);
        waiting_or_unknown(c, path);
    } else if (rc < 0)
        c->client->unreadable++;
    return 0;
}

int afv_counts_read(AfvCounts *out, int (*stopped)(void *ud), void (*progress)(void *ud, int files), void *ud)
{
    static Count c; /* the worker's: one count at a time */
    char dir[600];
    int rc = 0, k;
    memset(out, 0, sizeof(*out));
    memset(&c, 0, offsetof(Count, work));
    c.out = out;
    c.stopped = stopped;
    c.progress = progress;
    c.ud = ud;
    c.budget = AFV_COUNTS_SCAN_MAX;
    if ((k = list(AFV_APP_INBOX, "the inbox", client_seen, &c, &c.budget)) < 0)
        rc = k;
    if (!rc && (k = list(AFV_APP_OUTBOX, "the outbox", client_seen, &c, &c.budget)) < 0)
        rc = k;
    for (int i = 0; !rc && i < out->clients && !stop_now(&c); i++) {
        c.client = &out->c[i];
        snprintf(dir, sizeof(dir), "%s/%s", AFV_APP_INBOX, c.client->name);
        if ((k = list(dir, "a client's inbox", note_file, &c, &c.budget)) < 0)
            rc = k;
        else if (k > 0)
            out->truncated = 1;
        snprintf(dir, sizeof(dir), "%s/%s", AFV_APP_OUTBOX, c.client->name);
        if (!rc && (k = list(dir, "a client's outbox", result_file, &c, &c.budget)) < 0)
            rc = k;
        else if (k > 0)
            out->truncated = 1;
    }
    if (!rc && stop_now(&c))
        rc = AFV_E_CANCELLED;
    if (progress)
        progress(ud, out->files);
    return out->rc = rc;
}
