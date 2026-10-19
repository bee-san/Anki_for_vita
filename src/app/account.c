/* The account file (src/account.h). */
#include "account.h"

#include <psp2/io/dirent.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <stdio.h>
#include <string.h>

#include "applog.h"
#include "errors.h"
#include "json.h"
#include "secure_wipe.h"
#include "utf.h"

#define MISSING ((int)0x80010002u) /* ENOENT */
#define DATA_DIR AFV_APP_ROOT
#define NAME "account.json"         /* the file's own name in AFV_APP_PRIVATE: the only names logged */
#define VERSION 1
/* The JSON tokens of a file at most AFV_ACCOUNT_MAX bytes and the strings copied out of it: a
 * valid file has 11 tokens; jsmn counts any file's tokens first, so a file of nested brackets asks
 * for far more than this and is refused as malformed (src/json.c's allocation fails). */
#define WORK (AFV_ACCOUNT_MAX * 2 + 512)

/* ---------------- the values ---------------- */

/* Printable ASCII, no space (an endpoint, a host key): 1 when s is, and shorter than cap. */
static int printable(const char *s, size_t cap, size_t *len)
{
    size_t n = 0;
    for (; s[n]; n++)
        if ((unsigned char)s[n] <= 0x20 || (unsigned char)s[n] >= 0x7F || n + 1 >= cap)
            return 0;
    *len = n;
    return 1;
}

/* A user name: UTF-8 (src/utf.c's decoder gives U+FFFD for a byte it cannot decode, consuming that
 * one byte), no control character. */
static int user_ok(const char *s, size_t cap, size_t *len)
{
    size_t n = strlen(s), at = 0;
    if (n + 1 > cap)
        return 0;
    while (at < n) {
        size_t from = at;
        uint32_t cp = afv_utf8_next(s, n, &at);
        if (cp < 0x20 || cp == 0x7F || (cp >= 0x80 && cp < 0xA0) || (cp == 0xFFFD && at - from == 1))
            return 0;
    }
    *len = n;
    return 1;
}

static int check_values(const char *endpoint, const char *user, const char *hkey)
{
    size_t n;
    if (strlen(endpoint) >= AFV_ENDPOINT_MAX || strlen(user) >= AFV_USER_MAX ||
        strlen(hkey) >= AFV_ACCOUNT_HKEY_MAX)
        return AFV_E_TOO_LARGE;
    if (!printable(endpoint, AFV_ENDPOINT_MAX, &n) || !n || !user_ok(user, AFV_USER_MAX, &n) || !n ||
        !printable(hkey, AFV_ACCOUNT_HKEY_MAX, &n) || !n)
        return AFV_E_PARSE;
    return 0;
}

/* ---------------- reading ---------------- */

/* path's whole file into text (at most AFV_ACCOUNT_MAX bytes, NUL-terminated): its length, 1 + the
 * limit for a longer one, or the open's error (MISSING when there is none), another negative error. */
static int read_text(const char *path, const char *name, char text[AFV_ACCOUNT_MAX + 2])
{
    SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    int used = 0, n, closed;
    if (fd < 0) {
        if (fd != MISSING)
            afv_log("sync account: open %s failed 0x%08X", name, (unsigned)fd);
        return fd;
    }
    /* one byte past the limit tells a longer file */
    while (used < AFV_ACCOUNT_MAX + 1) {
        n = sceIoRead(fd, text + used, (SceSize)(AFV_ACCOUNT_MAX + 1 - used));
        if (n < 0) {
            afv_log("sync account: read %s failed 0x%08X", name, (unsigned)n);
            sceIoClose(fd);
            return AFV_E_SYNC_LOCAL;
        }
        if (!n)
            break;
        used += n;
    }
    if ((closed = sceIoClose(fd)) < 0) {
        afv_log("sync account: close %s failed 0x%08X", name, (unsigned)closed);
        return AFV_E_SYNC_LOCAL;
    }
    text[used] = '\0';
    return used;
}

static int hex_digit(char h)
{
    return h >= '0' && h <= '9' ? h - '0' : h >= 'a' && h <= 'f' ? h - 'a' + 10 : h >= 'A' && h <= 'F' ? h - 'A' + 10 : -1;
}

/* A string token's escapes: \" \\ \/ and \u of a character from U+0020 on (not U+007F). Every other
 * one is a control character, which no value holds; \u0000 would cut the value short unseen. */
static int escapes_ok(const char *s, int n)
{
    for (int k = 0; k < n; k++) {
        unsigned v = 0;
        if (s[k] != '\\')
            continue;
        if (++k >= n)
            return 0;
        if (s[k] == '"' || s[k] == '\\' || s[k] == '/')
            continue;
        if (s[k] != 'u' || k + 4 >= n)
            return 0;
        for (int q = 1; q <= 4; q++) {
            int d = hex_digit(s[k + q]);
            if (d < 0)
                return 0;
            v = v * 16 + (unsigned)d;
        }
        if (v < 0x20 || v == 0x7F)
            return 0;
        k += 4;
    }
    return 1;
}

/* String token i into out (cap bytes with its NUL), unescaped: 0, or -1 (not a string, too long). */
static int copy_string(AfvArena *w, const AfvJson *j, int i, char *out, size_t cap)
{
    char *s;
    size_t n;
    if (!afv_json_is_type(j, i, JSMN_STRING) || !escapes_ok(j->js + j->t[i].start, j->t[i].end - j->t[i].start) ||
        !(s = afv_json_str(w, j, i)))
        return -1;
    n = strlen(s);
    if (n + 1 > cap)
        return -1;
    memcpy(out, s, n + 1);
    return 0;
}

/* A whole non-negative integer token, digits only (seconds: up to 18 digits). */
static int digits(const AfvJson *j, int i, int64_t *out)
{
    int64_t v = 0;
    int n;
    const char *s;
    if (!afv_json_is_type(j, i, JSMN_PRIMITIVE))
        return -1;
    s = j->js + j->t[i].start;
    n = j->t[i].end - j->t[i].start;
    if (n < 1 || n > 18)
        return -1;
    for (int k = 0; k < n; k++) {
        if (s[k] < '0' || s[k] > '9')
            return -1;
        v = v * 10 + (s[k] - '0');
    }
    *out = v;
    return 0;
}

/* The object's keys are known ones, each once. */
static int keys_ok(const AfvJson *j)
{
    static const char *const known[] = {"v", "endpoint", "user", "hkey", "last_sync"};
    unsigned seen = 0;
    int i = 1;
    for (int k = 0; k < j->t[0].size; k++) {
        int which = -1;
        if (!afv_json_is_type(j, i, JSMN_STRING))
            return 0;
        for (unsigned q = 0; q < sizeof(known) / sizeof(known[0]); q++)
            if ((size_t)(j->t[i].end - j->t[i].start) == strlen(known[q]) &&
                !memcmp(j->js + j->t[i].start, known[q], strlen(known[q])))
                which = (int)q;
        if (which < 0 || (seen & (1u << which)))
            return 0;
        seen |= 1u << which;
        i = afv_json_skip(j, i + 1);
    }
    return 1;
}

/* text (len bytes) as the account: 0, or AFV_E_PARSE. hkey may be NULL. */
static int parse(const char *text, int len, AfvArena *w, AfvSyncAccount *a, char *hkey)
{
    AfvJson j;
    int64_t v;
    int at = 0, end = len, i;
    char key[AFV_ACCOUNT_HKEY_MAX];
    int rc = AFV_E_PARSE;
    while (at < end && (text[at] == ' ' || text[at] == '\t' || text[at] == '\r' || text[at] == '\n'))
        at++;
    while (end > at && (text[end - 1] == ' ' || text[end - 1] == '\t' || text[end - 1] == '\r' ||
                        text[end - 1] == '\n'))
        end--;
    if ((int)strlen(text) != len || at >= end || afv_json_parse(w, text + at, (size_t)(end - at), &j) < 0)
        goto done;
    /* one object, the whole text, with the known keys once each */
    if (j.t[0].type != JSMN_OBJECT || j.t[0].start != 0 || j.t[0].end != end - at || !keys_ok(&j))
        goto done;
    if (digits(&j, afv_json_obj_get(&j, 0, "v"), &v) < 0 || v != VERSION)
        goto done;
    if (copy_string(w, &j, afv_json_obj_get(&j, 0, "endpoint"), a->endpoint, sizeof(a->endpoint)) < 0 ||
        copy_string(w, &j, afv_json_obj_get(&j, 0, "user"), a->user, sizeof(a->user)) < 0 ||
        copy_string(w, &j, afv_json_obj_get(&j, 0, "hkey"), key, sizeof(key)) < 0)
        goto done;
    i = afv_json_obj_get(&j, 0, "last_sync"); /* the contract's file has none: never synced */
    a->last_sync = 0;
    if (i >= 0 && digits(&j, i, &a->last_sync) < 0)
        goto done;
    if (check_values(a->endpoint, a->user, key) < 0)
        goto done;
    a->signed_in = 1;
    if (hkey)
        memcpy(hkey, key, sizeof(key));
    rc = 0;
done:
    afv_secure_wipe(key, sizeof(key));
    return rc;
}

/* The account (and its key, when hkey is not NULL). */
static int load(AfvSyncAccount *a, char *hkey)
{
    char text[AFV_ACCOUNT_MAX + 2];
    unsigned char work[WORK] __attribute__((aligned(8)));
    AfvArena w;
    const char *name = NAME;
    int n, rc;
    memset(a, 0, sizeof(*a));
    if (hkey)
        hkey[0] = '\0';
    n = read_text(AFV_APP_ACCOUNT, NAME, text);
    if (n == MISSING) {
        /* a save stopped between its two renames left the old account as the backup only */
        name = NAME ".bak";
        n = read_text(AFV_ACCOUNT_BAK, name, text);
        if (n == MISSING)
            return 0;
        if (n >= 0)
            afv_log("sync account: %s missing, %s read (a save was interrupted)", NAME, name);
    }
    if (n < 0) { /* an open, read or close that failed (logged) */
        rc = AFV_E_SYNC_LOCAL;
        goto done;
    }
    if (n > AFV_ACCOUNT_MAX) {
        afv_log("sync account: %s is over %d bytes: unreadable", name, AFV_ACCOUNT_MAX);
        rc = AFV_E_TOO_LARGE;
        goto done;
    }
    afv_arena_init(&w, work, sizeof(work));
    rc = parse(text, n, &w, a, hkey);
    if (rc < 0)
        afv_log("sync account: %s (%d bytes) is not an account file: unreadable", name, n);
done:
    if (rc < 0) {
        memset(a, 0, sizeof(*a));
        if (hkey)
            afv_secure_wipe(hkey, AFV_ACCOUNT_HKEY_MAX);
    }
    afv_secure_wipe(text, sizeof(text));
    afv_secure_wipe(work, sizeof(work));
    return rc;
}

/* AFV_EXTRA_ROOTS is there and not empty (src/core/engine.c's rule): the Account page says so. */
static int extra_roots_present(void)
{
    SceIoStat st;
    memset(&st, 0, sizeof(st));
    return sceIoGetstat(AFV_APP_EXTRA_ROOTS, &st) >= 0 && SCE_S_ISREG(st.st_mode) && st.st_size > 0;
}

int afv_account_load(AfvSyncAccount *a)
{
    int rc = load(a, NULL);
    if (rc == 0)
        a->extra_roots = extra_roots_present();
    return rc;
}

int afv_account_key(AfvSyncAccount *a, char hkey[AFV_ACCOUNT_HKEY_MAX])
{
    return load(a, hkey);
}

/* ---------------- writing ---------------- */

static int io_fail(const char *step, const char *name, int rc)
{
    afv_log("sync account: %s %s failed 0x%08X", step, name, (unsigned)rc);
    return AFV_E_SYNC_LOCAL;
}

/* 1: the file is there, 0: it is not, < 0: unknown (a failed getstat that is not "missing"). */
static int present(const char *path)
{
    SceIoStat st;
    int rc;
    memset(&st, 0, sizeof(st));
    rc = sceIoGetstat(path, &st);
    return rc >= 0 ? 1 : rc == MISSING ? 0 : rc;
}

/* The temporary file, written whole, flushed and closed: 0, or AFV_E_SYNC_LOCAL (it is removed). */
static int write_temp(const char *text, size_t len)
{
    SceUID fd = sceIoOpen(AFV_ACCOUNT_TMP, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    size_t done = 0;
    int rc = 0, k;
    if (fd < 0)
        return io_fail("open", NAME ".tmp", fd);
    while (!rc && done < len) {
        k = sceIoWrite(fd, text + done, (SceSize)(len - done));
        if (k <= 0 || (size_t)k > len - done)
            rc = io_fail("write", NAME ".tmp", k);
        else
            done += (size_t)k;
    }
    if (!rc && (k = sceIoSyncByFd(fd, 0)) < 0)
        rc = io_fail("flush", NAME ".tmp", k);
    if ((k = sceIoClose(fd)) < 0 && !rc)
        rc = io_fail("close", NAME ".tmp", k);
    if (rc)
        sceIoRemove(AFV_ACCOUNT_TMP);
    return rc;
}

/* The backup copy goes once the new file is in place: it holds the previous host key. A removal
 * that fails is logged; sign out removes it then. */
static void drop_backup(void)
{
    int rc;
    if (present(AFV_ACCOUNT_BAK) == 0)
        return;
    if ((rc = sceIoRemove(AFV_ACCOUNT_BAK)) < 0 && rc != MISSING)
        io_fail("remove", NAME ".bak", rc);
    else if ((rc = sceIoSync("ux0:", 0)) < 0)
        io_fail("sync after removing", NAME ".bak", rc);
}

int afv_account_save(const char *endpoint, const char *user, const char *hkey, int64_t last_sync)
{
    unsigned char work[AFV_ACCOUNT_MAX + 512] __attribute__((aligned(8)));
    AfvArena w;
    AfvBuf b;
    char number[24];
    int rc, moved = 0, there;
    if (!endpoint || !user || !hkey)
        return AFV_E_PARSE;
    if (!endpoint[0])
        endpoint = AFV_ANKIWEB;
    if ((rc = check_values(endpoint, user, hkey)) < 0 || last_sync < 0) {
        afv_log("sync account: save refused: %s", rc == AFV_E_TOO_LARGE ? "a value is too long"
                                                                       : "a value is empty or not allowed");
        return rc < 0 ? rc : AFV_E_PARSE;
    }
    afv_arena_init(&w, work, sizeof(work));
    afv_buf_init(&b, &w);
    snprintf(number, sizeof(number), "%lld", (long long)last_sync);
    afv_buf_printf(&b, "{\"v\":%d,\"endpoint\":", VERSION);
    afv_json_write_string(&b, endpoint);
    afv_buf_puts(&b, ",\"user\":");
    afv_json_write_string(&b, user);
    afv_buf_puts(&b, ",\"hkey\":");
    afv_json_write_string(&b, hkey);
    afv_buf_printf(&b, ",\"last_sync\":%s}\n", number);
    if (b.oom || b.len > AFV_ACCOUNT_MAX) { /* not reached: check_values bounds every value */
        rc = AFV_E_TOO_LARGE;
        goto done;
    }
    sceIoMkdir(DATA_DIR, 0777); /* each fails when it exists */
    sceIoMkdir(AFV_APP_PRIVATE, 0777);
    /* 1. the new file under its temporary name, flushed and closed */
    if ((rc = write_temp((const char *)b.data, b.len)) < 0)
        goto done;
    /* 2. the old file becomes the backup (sceIoRename does not replace a file that exists). With no
     *    old file, a backup there is the only copy of the old account (an interrupted save): kept. */
    there = present(AFV_APP_ACCOUNT);
    if (there < 0) {
        rc = io_fail("getstat", NAME, there);
        sceIoRemove(AFV_ACCOUNT_TMP);
        goto done;
    }
    if (there) {
        int k;
        if (present(AFV_ACCOUNT_BAK) != 0 && (k = sceIoRemove(AFV_ACCOUNT_BAK)) < 0 && k != MISSING) {
            rc = io_fail("remove", NAME ".bak", k);
            sceIoRemove(AFV_ACCOUNT_TMP);
            goto done;
        }
        if ((k = sceIoRename(AFV_APP_ACCOUNT, AFV_ACCOUNT_BAK)) < 0) {
            rc = io_fail("rename", NAME " to " NAME ".bak", k);
            sceIoRemove(AFV_ACCOUNT_TMP);
            goto done;
        }
        moved = 1;
    }
    /* 3. the new file in place; on failure the old one is put back */
    {
        int k = sceIoRename(AFV_ACCOUNT_TMP, AFV_APP_ACCOUNT);
        if (k < 0) {
            rc = io_fail("rename", NAME ".tmp to " NAME, k);
            if (moved && (k = sceIoRename(AFV_ACCOUNT_BAK, AFV_APP_ACCOUNT)) < 0)
                io_fail("rename back", NAME ".bak to " NAME, k); /* the load still finds the backup */
            sceIoRemove(AFV_ACCOUNT_TMP);
            sceIoSync("ux0:", 0);
            goto done;
        }
    }
    /* 4. the memory card synced: the directory's entries with the file */
    {
        int k = sceIoSync("ux0:", 0);
        if (k < 0)
            rc = io_fail("sync", "ux0:", k);
    }
    /* 5. the previous key's copy goes */
    drop_backup();
done:
    afv_secure_wipe(work, sizeof(work));
    return rc;
}

/* ---------------- signing out ---------------- */

/* Removes path (name: its name for the log): 0 when it is gone or was never there, else the error. */
static int remove_file(const char *path, const char *name)
{
    int rc = sceIoRemove(path);
    if (rc >= 0 || rc == MISSING)
        return 0;
    io_fail("remove", name, rc);
    return rc;
}

int afv_account_sign_out(void)
{
    static const char *const names[] = {NAME, NAME ".tmp", NAME ".bak"};
    char path[sizeof(AFV_APP_PRIVATE) + 260];
    int failed = 0, removed = 0, rc;
    SceUID d;
    for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        snprintf(path, sizeof(path), "%s/%s", AFV_APP_PRIVATE, names[i]);
        failed |= remove_file(path, names[i]) < 0;
    }
    /* any other copy beside them: account.json<anything> (an engine's or an older build's temporary or
     * backup name). A directory that cannot be listed is logged; the three names are removed above. */
    if (present(AFV_APP_PRIVATE) == 1) {
        if ((d = sceIoDopen(AFV_APP_PRIVATE)) < 0) {
            io_fail("dopen", "private", d);
            failed = 1;
        } else {
            SceIoDirent ent;
            for (;;) {
                memset(&ent, 0, sizeof(ent));
                if ((rc = sceIoDread(d, &ent)) <= 0) {
                    if (rc < 0) {
                        io_fail("dread", "private", rc);
                        failed = 1;
                    }
                    break;
                }
                if (strncmp(ent.d_name, NAME, strlen(NAME)) || !SCE_S_ISREG(ent.d_stat.st_mode))
                    continue;
                if (snprintf(path, sizeof(path), "%s/%s", AFV_APP_PRIVATE, ent.d_name) >= (int)sizeof(path))
                    continue; /* (a name too long for the path is not one this app wrote) */
                if (remove_file(path, "a copy of " NAME) < 0)
                    failed = 1;
                else
                    removed++;
            }
            sceIoDclose(d);
        }
    }
    if ((rc = sceIoSync("ux0:", 0)) < 0) {
        io_fail("sync after signing out on", "ux0:", rc);
        failed = 1;
    }
    afv_log("sync account: sign out: %s (%d other copies removed)",
            failed ? "a file could not be removed or the card not synced" : "the account's files are gone", removed);
    return failed ? AFV_E_SYNC_LOCAL : 0;
}

/* ---------------- the endpoint's host ---------------- */

void afv_endpoint_host(const char *endpoint, char *out, size_t cap)
{
    const char *p = endpoint, *end, *at, *colon;
    size_t n;
    if (!cap)
        return;
    out[0] = '\0';
    if (!p)
        return;
    if (!strncmp(p, "https://", 8))
        p += 8;
    else if (!strncmp(p, "http://", 7))
        p += 7;
    else
        return;
    end = p;
    while (*end && *end != '/' && *end != '?' && *end != '#')
        end++;
    /* never a user name or a password before an @ */
    for (at = end; at > p; at--)
        if (at[-1] == '@') {
            p = at;
            break;
        }
    if (*p == '[') { /* an IPv6 address */
        const char *close = memchr(p, ']', (size_t)(end - p));
        colon = close ? close + 1 : end;
    } else {
        colon = memchr(p, ':', (size_t)(end - p));
        if (!colon)
            colon = end;
    }
    n = (size_t)(colon - p);
    if (n + 1 > cap)
        n = cap - 1;
    memcpy(out, p, n);
    out[n] = '\0';
}

int afv_endpoint_is_ankiweb(const char *endpoint)
{
    char host[AFV_ENDPOINT_MAX];
    size_t n;
    afv_endpoint_host(endpoint, host, sizeof(host));
    for (char *c = host; *c; c++)
        if (*c >= 'A' && *c <= 'Z')
            *c = (char)(*c + 32);
    n = strlen(host);
    return !strcmp(host, "ankiweb.net") || (n > 12 && !strcmp(host + n - 12, ".ankiweb.net"));
}
