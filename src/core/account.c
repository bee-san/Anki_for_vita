/* The sync account, ROOT/private/account.json (account.h). */
#include "account.h"

#include <string.h>

#include "errors.h"
#include "jstream.h"
#include "names.h"

#define PREFIX "account.json" /* every copy's name starts with it */

void afv_account_wipe(AfvAccount *a)
{
    volatile unsigned char *p = (volatile unsigned char *)a;
    for (size_t i = 0; i < sizeof(*a); i++)
        p[i] = 0;
}

static void wipe_bytes(void *b, size_t n)
{
    volatile unsigned char *p = (volatile unsigned char *)b;
    while (n--)
        *p++ = 0;
}

static int path_of(char *out, size_t cap, const char *root, const char *rel)
{
    size_t r = strlen(root), l = strlen(rel);
    if (r + 1 + l + 1 > cap)
        return AFV_E_SYNC_LOCAL;
    memcpy(out, root, r);
    out[r] = '/';
    memcpy(out + r + 1, rel, l + 1);
    return 0;
}

/* ---------------- the values ---------------- */

/* 0x21-0x7E only, 1 to cap-1 bytes: 0, AFV_E_PARSE or AFV_E_TOO_LARGE. */
static int printable(const char *s, size_t cap)
{
    size_t n = strlen(s);
    if (!n)
        return AFV_E_PARSE;
    for (size_t i = 0; i < n; i++)
        if ((unsigned char)s[i] < 0x21 || (unsigned char)s[i] > 0x7E)
            return AFV_E_PARSE;
    return n >= cap ? AFV_E_TOO_LARGE : 0;
}

/* Valid UTF-8 with no control character (C0, DEL, C1), 1 to cap-1 bytes. */
static int user_ok(const char *s, size_t cap)
{
    size_t n = strlen(s);
    const unsigned char *p = (const unsigned char *)s;
    if (!n || !afv_utf8_valid(s, n))
        return AFV_E_PARSE;
    for (size_t i = 0; i < n; i++) {
        if (p[i] < 0x20 || p[i] == 0x7F)
            return AFV_E_PARSE;
        if (p[i] == 0xC2 && i + 1 < n && p[i + 1] >= 0x80 && p[i + 1] <= 0x9F)
            return AFV_E_PARSE; /* C1 */
    }
    return n >= cap ? AFV_E_TOO_LARGE : 0;
}

static int sha_ok(const char *s)
{
    if (strlen(s) != 64)
        return 0;
    for (int i = 0; i < 64; i++)
        if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f')))
            return 0;
    return 1;
}

static int check(const AfvAccount *a)
{
    char lower[AFV_ENDPOINT_MAX];
    int rc;
    if ((rc = printable(a->endpoint, sizeof(a->endpoint))) || (rc = user_ok(a->user, sizeof(a->user))) ||
        (rc = printable(a->hkey, sizeof(a->hkey))))
        return rc;
    if (afv_endpoint_lower(a->endpoint, lower, sizeof(lower)) || strcmp(lower, a->endpoint))
        return AFV_E_PARSE; /* (one grammar, its host lower-cased: what the pages show is what is used) */
    if (!a->roots_sha256[0] && !a->roots_host[0])
        return 0;
    if (!sha_ok(a->roots_sha256))
        return AFV_E_PARSE;
    return printable(a->roots_host, sizeof(a->roots_host));
}

/* ---------------- reading ---------------- */

/* path whole into buf (at most cap bytes): 0, AFV_FS_ABSENT, AFV_E_TOO_LARGE, or < 0. */
static int read_bounded(const AfvFs *fs, const char *path, char *buf, size_t cap, size_t *len)
{
    void *fh;
    int k = 0, rc = 0;
    char extra;
    *len = 0;
    if (fs->open(fs->ud, path, 'r', &fh))
        return AFV_FS_ABSENT;
    while (*len < cap && (k = fs->read(fs->ud, fh, buf + *len, cap - *len)) > 0)
        *len += (size_t)k;
    if (k < 0)
        rc = AFV_E_SYNC_LOCAL;
    else if (*len == cap && fs->read(fs->ud, fh, &extra, 1) > 0)
        rc = AFV_E_TOO_LARGE;
    fs->close(fs->ud, fh, 0);
    return rc;
}

static int copy_str(const AfvJp *p, char *out, size_t cap)
{
    if (p->trunc || p->str_len >= cap || memchr(p->str, 0, p->str_len))
        return -1;
    memcpy(out, p->str, p->str_len + 1);
    return 0;
}

/* The strict reader: 0, or -1 (not an account of version 1). */
static int parse(const char *t, size_t n, AfvAccount *a)
{
    static const char *const keys[] = {"v", "endpoint", "user", "hkey", "roots_sha256", "roots_host"};
    char str[AFV_ACCOUNT_MAX + 64];
    int seen[6] = {0}, rc = -1;
    AfvJp p;
    if (!n || memchr(t, 0, n) || !afv_utf8_valid(t, n))
        return -1;
    afv_jp_init_mem(&p, t, n, str, sizeof(str));
    if (afv_jp_next(&p) != AFV_JP_OBJ)
        goto out;
    for (;;) {
        AfvJpTok tok = afv_jp_next(&p);
        int k = -1;
        if (tok == AFV_JP_OBJ_END)
            break;
        if (tok != AFV_JP_KEY)
            goto out;
        for (int i = 0; i < 6; i++)
            if (afv_jp_str_is(&p, keys[i]))
                k = i;
        if (k < 0 || seen[k]++) /* (an unknown key, or one twice) */
            goto out;
        if (k == 0) {
            int64_t v;
            if (afv_jp_next(&p) != AFV_JP_NUM || afv_jp_int(&p, &v) || v != 1)
                goto out;
            continue;
        }
        if (afv_jp_next(&p) != AFV_JP_STR)
            goto out;
        if (copy_str(&p, k == 1   ? a->endpoint
                         : k == 2 ? a->user
                         : k == 3 ? a->hkey
                         : k == 4 ? a->roots_sha256
                                  : a->roots_host,
                     k == 1   ? sizeof(a->endpoint)
                     : k == 2 ? sizeof(a->user)
                     : k == 3 ? sizeof(a->hkey)
                     : k == 4 ? sizeof(a->roots_sha256)
                              : sizeof(a->roots_host)))
            goto out;
    }
    if (afv_jp_next(&p) != AFV_JP_EOF || !seen[0] || !seen[1] || !seen[2] || !seen[3] || seen[4] != seen[5] ||
        check(a))
        goto out;
    rc = 0;
out:
    wipe_bytes(str, sizeof(str));
    return rc;
}

int afv_account_read(const AfvFs *fs, const char *root, AfvAccount *out)
{
    char path[AFV_PATH_MAX], old[AFV_PATH_MAX], text[AFV_ACCOUNT_MAX];
    size_t len = 0;
    int rc;
    memset(out, 0, sizeof(*out));
    if (path_of(path, sizeof(path), root, AFV_ACCOUNT) || path_of(old, sizeof(old), root, AFV_ACCOUNT ".old"))
        return AFV_E_SYNC_LOCAL;
    rc = read_bounded(fs, path, text, sizeof(text), &len);
    if (rc == AFV_FS_ABSENT) /* (a write stopped between its two renames leaves only the .old) */
        rc = read_bounded(fs, old, text, sizeof(text), &len);
    if (rc == AFV_FS_ABSENT)
        return 1;
    if (rc || parse(text, len, out)) {
        afv_account_wipe(out);
        rc = AFV_E_SYNC_LOCAL;
    }
    wipe_bytes(text, sizeof(text));
    return rc;
}

/* ---------------- writing ---------------- */

typedef struct {
    AfvSink sink;
    char *buf;
    size_t len, cap;
} Buf;

static int buf_write(void *ud, const void *p, size_t n)
{
    Buf *b = (Buf *)ud;
    if (n >= b->cap - b->len)
        return AFV_E_TOO_LARGE;
    memcpy(b->buf + b->len, p, n);
    b->len += n;
    return 0;
}

int afv_account_write(const AfvFs *fs, const char *root, const AfvAccount *a)
{
    char path[AFV_PATH_MAX], dir[AFV_PATH_MAX], text[AFV_ACCOUNT_MAX];
    AfvAccount c = *a;
    Buf b;
    int rc;
    if (!c.endpoint[0])
        memcpy(c.endpoint, AFV_ANKIWEB, sizeof(AFV_ANKIWEB));
    if ((rc = check(&c))) {
        afv_account_wipe(&c);
        return rc;
    }
    memset(&b, 0, sizeof(b));
    b.sink.write = buf_write;
    b.sink.ud = &b;
    b.buf = text;
    b.cap = sizeof(text);
    afv_sink_puts(&b.sink, "{\"v\":1,\"endpoint\":");
    afv_sink_jstr(&b.sink, c.endpoint, strlen(c.endpoint));
    afv_sink_puts(&b.sink, ",\"user\":");
    afv_sink_jstr(&b.sink, c.user, strlen(c.user));
    afv_sink_puts(&b.sink, ",\"hkey\":");
    afv_sink_jstr(&b.sink, c.hkey, strlen(c.hkey));
    if (c.roots_sha256[0]) {
        afv_sink_puts(&b.sink, ",\"roots_sha256\":");
        afv_sink_jstr(&b.sink, c.roots_sha256, strlen(c.roots_sha256));
        afv_sink_puts(&b.sink, ",\"roots_host\":");
        afv_sink_jstr(&b.sink, c.roots_host, strlen(c.roots_host));
    }
    afv_sink_puts(&b.sink, "}\n");
    afv_account_wipe(&c);
    rc = b.sink.err;
    if (!rc && !(rc = path_of(path, sizeof(path), root, AFV_ACCOUNT)) &&
        !(rc = path_of(dir, sizeof(dir), root, AFV_PRIVATE))) {
        fs->mkdir(fs->ud, root);
        fs->mkdir(fs->ud, dir);
        rc = afv_fs_replace(fs, path, text, b.len) ? AFV_E_SYNC_LOCAL : 0;
    }
    wipe_bytes(text, sizeof(text));
    return rc == AFV_E_TOO_LARGE ? AFV_E_TOO_LARGE : rc ? AFV_E_SYNC_LOCAL : 0;
}

/* ---------------- sign-out ---------------- */

typedef struct {
    const AfvFs *fs;
    const char *dir;
    int failed;
} Rm;

static int rm_copy(void *ctx, const char *name, int is_dir)
{
    Rm *r = (Rm *)ctx;
    char p[AFV_PATH_MAX];
    if (is_dir || strncmp(name, PREFIX, sizeof(PREFIX) - 1))
        return 0;
    if (path_of(p, sizeof(p), r->dir, name) || r->fs->remove(r->fs->ud, p))
        r->failed = 1;
    return 0;
}

int afv_account_remove(const AfvFs *fs, const char *root)
{
    static const char *const names[] = {AFV_ACCOUNT, AFV_ACCOUNT ".tmp", AFV_ACCOUNT ".old", AFV_ACCOUNT ".bak"};
    char dir[AFV_PATH_MAX], p[AFV_PATH_MAX];
    Rm r;
    int rc = 0;
    if (path_of(dir, sizeof(dir), root, AFV_PRIVATE))
        return AFV_E_SYNC_LOCAL;
    /* the usual names first, so that a folder that cannot be listed still loses them */
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++)
        if (path_of(p, sizeof(p), root, names[i]) || fs->remove(fs->ud, p))
            rc = AFV_E_SYNC_LOCAL;
    r.fs = fs;
    r.dir = dir;
    r.failed = 0;
    if (fs->list(fs->ud, dir, rm_copy, &r) || r.failed)
        rc = AFV_E_SYNC_LOCAL;
    if (fs->sync(fs->ud, dir))
        rc = AFV_E_SYNC_LOCAL;
    return rc;
}

/* ---------------- the host name ---------------- */

void afv_endpoint_host(const char *endpoint, char *out, size_t cap)
{
    const char *p = endpoint, *end, *colon;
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
    for (const char *at = end; at > p; at--) /* never a user name or a password before an @ */
        if (at[-1] == '@') {
            p = at;
            break;
        }
    if (*p == '[') { /* an IPv6 address, with its brackets */
        const char *close = (const char *)memchr(p, ']', (size_t)(end - p));
        colon = close ? close + 1 : end;
    } else {
        colon = (const char *)memchr(p, ':', (size_t)(end - p));
        if (!colon)
            colon = end;
    }
    n = (size_t)(colon - p);
    if (n + 1 > cap)
        n = cap - 1;
    memcpy(out, p, n);
    out[n] = '\0';
}

/* ---------------- the endpoint's grammar (audit-afv-app F1) ---------------- */

/* "https://" HOST [":" PORT] [PATH]: HOST is [A-Za-z0-9.-] (not starting or ending with "." or "-",
 * no ".."), or a bracketed IPv6 literal of [0-9A-Fa-f:.]; PORT 1-65535; PATH "/" then [A-Za-z0-9._~/-].
 * Nothing else: no userinfo, no backslash, no percent-escape, no query, no fragment, no white space,
 * so the host the pages show is the host the bridge connects to. */
int afv_endpoint_ok(const char *e)
{
    const char *p, *h;
    size_t n, hl;
    if (!e || (n = strlen(e)) >= AFV_ENDPOINT_MAX || strncmp(e, "https://", 8))
        return 0;
    p = h = e + 8;
    if (*p == '[') {
        p++;
        while ((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f') || (*p >= 'A' && *p <= 'F') || *p == ':' ||
               *p == '.')
            p++;
        if (*p != ']' || p == h + 1)
            return 0;
        p++;
    } else {
        while ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '.' ||
               *p == '-')
            p++;
        hl = (size_t)(p - h);
        if (!hl || h[0] == '.' || h[0] == '-' || h[hl - 1] == '.' || h[hl - 1] == '-')
            return 0;
        for (size_t i = 0; i + 1 < hl; i++)
            if (h[i] == '.' && h[i + 1] == '.')
                return 0;
    }
    if (*p == ':') {
        long port = 0;
        int digits = 0;
        p++;
        while (*p >= '0' && *p <= '9' && digits < 6) {
            port = port * 10 + (*p++ - '0');
            digits++;
        }
        if (!digits || port < 1 || port > 65535)
            return 0;
    }
    if (*p == '\0')
        return 1;
    if (*p != '/')
        return 0;
    for (; *p; p++)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '.' ||
              *p == '_' || *p == '~' || *p == '/' || *p == '-'))
            return 0;
    return 1;
}

int afv_endpoint_lower(const char *e, char *out, size_t cap)
{
    size_t n;
    char *p;
    if (!afv_endpoint_ok(e) || (n = strlen(e)) >= cap)
        return AFV_E_PARSE;
    memcpy(out, e, n + 1);
    for (p = out + 8; *p && *p != '/' && *p != ':' && *p != ']'; p++) /* (the host; an IPv6 literal's hex too) */
        if (*p >= 'A' && *p <= 'Z')
            *p = (char)(*p + 32);
    if (out[8] == '[')
        for (p = out + 9; *p && *p != ']'; p++)
            if (*p >= 'A' && *p <= 'F')
                *p = (char)(*p + 32);
    return 0;
}

int afv_account_follow(AfvAccount *acc, const char *new_endpoint)
{
    char lower[AFV_ENDPOINT_MAX], old_host[AFV_ENDPOINT_MAX], new_host[AFV_ENDPOINT_MAX];
    if (!new_endpoint || !new_endpoint[0])
        return 0;
    if (afv_endpoint_lower(new_endpoint, lower, sizeof(lower)))
        return AFV_E_PARSE; /* (not of the grammar: the old endpoint stays) */
    if (!strcmp(lower, acc->endpoint))
        return 0;
    afv_endpoint_host(acc->endpoint, old_host, sizeof(old_host));
    afv_endpoint_host(lower, new_host, sizeof(new_host));
    if (acc->roots_sha256[0] && strcmp(new_host, acc->roots_host)) /* (the pin is for one host only) */
        acc->roots_sha256[0] = acc->roots_host[0] = '\0';
    memcpy(acc->endpoint, lower, strlen(lower) + 1);
    return strcmp(old_host, new_host) ? 2 : 1;
}
