#include "sync.h"
#include "sync_int.h"

#include <stdarg.h>
#include <string.h>

#include "errors.h"
#include "port.h"

#if defined(AFV_SYNC_ALLOW_HTTP) && defined(__vita__)
#error "AFV_SYNC_ALLOW_HTTP is a host test build's flag: the Vita's client refuses http://"
#endif

#define KEEPALIVE_MS 20000     /* a connection idle longer is not reused */
#define RC_REDIRECT 1          /* (internal) a 308 to s->endpoint */
#define ERROR_BODY_MAX 65536   /* an error's body, read and dropped */
#define JP_IN 16384
#define JP_STR 4096
#define FILE_BUF 65536
#define BOUNDARY "Anki-sync-boundary"

static void slog(AfvSync *s, const char *fmt, ...)
{
    char line[200];
    va_list ap;
    if (!s->log)
        return;
    va_start(ap, fmt);
    afv_vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    s->log(s->log_ud, line);
}

static void say(AfvSync *s, const char *fmt, ...)
{
    va_list ap;
    if (s->msg[0])
        return; /* the first failure's sentence is the one shown */
    va_start(ap, fmt);
    afv_vsnprintf(s->msg, sizeof(s->msg), fmt, ap);
    va_end(ap);
}

static void progress(AfvSync *s, int stage, uint64_t done, uint64_t total)
{
    if (s->progress)
        s->progress(s->ud, stage, done, total);
}

static int stopped(AfvSync *s)
{
    return (s->stopped && s->stopped(s->ud)) || (s->net->cancelled && s->net->cancelled(s->net->ud));
}

static uint64_t now_ms(AfvSync *s)
{
    return s->net->now_ms(s->net->ud);
}

/* ---------------- the endpoint ---------------- */

static int lower(int c)
{
    return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

static int prefix_ci(const char *s, const char *p)
{
    for (; *p; s++, p++)
        if (lower((unsigned char)*s) != *p)
            return 0;
    return 1;
}

int afv_sync_set_endpoint(AfvSync *s, const char *url)
{
    const char *p, *host, *path;
    size_t hn, pn;
    int tls, port;
    if (prefix_ci(url, "https://")) {
        tls = 1;
        p = url + 8;
    } else if (prefix_ci(url, "http://")) {
        tls = 0;
        p = url + 7;
#ifdef AFV_SYNC_ALLOW_HTTP /* a host test build's: never the Vita's (vita/CMakeLists.txt checks) */
        if (!s->allow_http)
#endif
        {
            say(s, "Only https:// servers can be used: the connection must be encrypted.");
            return AFV_E_TLS;
        }
    } else {
        say(s, "The server's address must start with https://.");
        return AFV_E_SYNC_SERVER;
    }
    host = p;
    while (*p && *p != ':' && *p != '/')
        p++;
    hn = (size_t)(p - host);
    if (!hn || hn >= sizeof(s->host)) {
        say(s, "The server's address has no host name.");
        return AFV_E_SYNC_SERVER;
    }
    for (size_t i = 0; i < hn; i++) { /* a DNS name or an IPv4 address: no user info, no IPv6 literal */
        int c = (unsigned char)host[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '.')) {
            say(s, "The server's host name has a character it cannot have.");
            return AFV_E_SYNC_SERVER;
        }
    }
    port = tls ? 443 : 80;
    if (*p == ':') {
        long v = 0;
        int digits = 0;
        for (p++; *p >= '0' && *p <= '9' && digits < 6; p++, digits++)
            v = v * 10 + (*p - '0');
        if (!digits || v < 1 || v > 65535 || (*p && *p != '/')) {
            say(s, "The server's port is not a number from 1 to 65535.");
            return AFV_E_SYNC_SERVER;
        }
        port = (int)v;
    }
    path = *p ? p : "/";
    pn = strlen(path);
    if (pn + 2 >= sizeof(s->prefix) || strpbrk(path, "?#") || strstr(path, "..")) {
        say(s, "The server's path is not one this can use.");
        return AFV_E_SYNC_SERVER;
    }
    for (size_t i = 0; i < pn; i++)
        if ((unsigned char)path[i] <= 0x20 || (unsigned char)path[i] >= 0x7F) {
            say(s, "The server's path is not one this can use.");
            return AFV_E_SYNC_SERVER;
        }
    if (s->connected && (strncmp(s->host, host, hn) || s->host[hn] || s->port != port || s->tls != tls))
        afv_sync_disconnect(s);
    memcpy(s->host, host, hn);
    s->host[hn] = '\0';
    memcpy(s->prefix, path, pn + 1);
    if (s->prefix[pn - 1] != '/') { /* the methods are below it: sync/meta, msync/begin */
        s->prefix[pn] = '/';
        s->prefix[pn + 1] = '\0';
    }
    s->port = port;
    s->tls = tls;
    {
        char portbuf[8] = "";
        if (tls ? port != 443 : port != 80)
            afv_snprintf(portbuf, sizeof(portbuf), ":%d", port);
        if (strlen(s->host) + strlen(s->prefix) + strlen(portbuf) + 9 > sizeof(s->endpoint)) {
            say(s, "The server's address is too long.");
            return AFV_E_SYNC_SERVER;
        }
        s->endpoint[0] = '\0';
        strcat(s->endpoint, tls ? "https://" : "http://");
        strcat(s->endpoint, s->host);
        strcat(s->endpoint, portbuf);
        strcat(s->endpoint, s->prefix);
    }
    return 0;
}

void afv_sync_new_session(AfvSync *s)
{
    static const char table[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    uint32_t v;
    char rev[8];
    int n = 0;
    s->net->random(s->net->ud, &v, sizeof(v));
    do { /* rslib simple_session_id: base 62 of a random u32 */
        rev[n++] = table[v % 62u];
        v /= 62u;
    } while (v);
    for (int i = 0; i < n; i++)
        s->skey[i] = rev[n - 1 - i];
    s->skey[n] = '\0';
}

/* ---------------- the connection ---------------- */

void afv_sync_disconnect(AfvSync *s)
{
    if (!s->connected)
        return;
    if (s->tls && !s->http.err)
        afv_tls_close(&s->t);
    s->net->close(s->net->ud, &s->raw);
    s->connected = 0;
}

static int conn_open(AfvSync *s)
{
    int rc, br = 0;
    if (s->connected && now_ms(s) - s->last_ms < KEEPALIVE_MS) {
        s->conn_reused = 1;
        return 0;
    }
    afv_sync_disconnect(s);
    s->conn_reused = 0;
    if (stopped(s))
        return AFV_E_CANCELLED;
    progress(s, AFV_SYNC_P_CONNECT, 0, 0);
    rc = s->net->connect(s->net->ud, s->host, s->port, AFV_SYNC_TIMEOUT_MS, AFV_SYNC_TIMEOUT_MS, &s->raw);
    if (rc) {
        if (rc != AFV_E_CANCELLED)
            say(s, "Could not connect to the server (check the Wi-Fi and the server's address).");
        return rc == AFV_E_CANCELLED ? rc : AFV_E_NET;
    }
    if (s->tls) {
        uint8_t seed[32];
        s->net->random(s->net->ud, seed, sizeof(seed));
        rc = afv_tls_open(&s->t, &s->raw, s->host, s->anchors, s->n_anchors, s->net->unix_time(s->net->ud), seed,
                          s->tls_buf, AFV_TLS_IOBUF, &br);
        memset(seed, 0, sizeof(seed));
        s->last_tls_err = br;
        if (rc) {
            s->net->close(s->net->ud, &s->raw);
            slog(s, "sync: TLS refused: BearSSL %d (%s)", br, afv_tls_error_text(br));
            if (rc == AFV_E_SYNC_CLOCK)
                say(s, "The Vita's clock is before the server's certificate: set the date and time in Settings.");
            else if (rc == AFV_E_TLS)
                say(s, "The secure connection was refused: %s.", afv_tls_error_text(br));
            else
                say(s, "The connection to the server failed.");
            return rc == AFV_E_SYNC_CLOCK || rc == AFV_E_TLS ? rc : AFV_E_NET;
        }
        s->stream = &s->t.stream;
    } else {
        s->stream = &s->raw;
    }
    s->connected = 1;
    return 0;
}

/* ---------------- a request ---------------- */

static int http_sink_write(void *ud, const void *p, size_t n)
{
    AfvSync *s = (AfvSync *)ud;
    int rc = afv_http_write(&s->http, p, n);
    if (!rc)
        s->sent_bytes += n;
    return rc;
}

static int net_error(AfvSync *s, int rc)
{
    if (rc == AFV_E_CANCELLED)
        return rc;
    if (rc == AFV_E_HTTP) {
        say(s, "The server's reply was not one this understands.");
        return AFV_E_HTTP;
    }
    say(s, "The connection to the server failed part way (check the Wi-Fi).");
    return rc == AFV_E_TLS ? AFV_E_TLS : AFV_E_NET;
}

/* A fixed buffer as a sink */
typedef struct {
    AfvSink sink;
    char *buf;
    size_t len, cap;
} Fixed;

static int fixed_write(void *ud, const void *p, size_t n)
{
    Fixed *f = (Fixed *)ud;
    if (n >= f->cap - f->len)
        return AFV_E_TOO_LARGE;
    memcpy(f->buf + f->len, p, n);
    f->len += n;
    f->buf[f->len] = '\0';
    return 0;
}

static void fixed_init(Fixed *f, char *buf, size_t cap)
{
    memset(f, 0, sizeof(*f));
    f->sink.write = fixed_write;
    f->sink.ud = f;
    f->buf = buf;
    f->cap = cap;
    buf[0] = '\0';
}

/* Starts a version-11 request: its headers, then its body through s->body (zstd raw blocks,
 * chunked or of a Content-Length known from the body's size, raw_len >= 0). */
static int req_start(AfvSync *s, const char *method, int64_t raw_len)
{
    char path[AFV_SYNC_URL_MAX + 32], extra[600];
    Fixed f;
    int rc;
    if (stopped(s))
        return AFV_E_CANCELLED;
    if ((rc = conn_open(s)))
        return rc;
    afv_snprintf(path, sizeof(path), "%s%s", s->prefix, method);
    /* the anki-sync header: {"v":11,"k":hkey,"c":client,"s":skey} (rslib SyncHeader) */
    fixed_init(&f, extra, sizeof(extra));
    afv_sink_puts(&f.sink, "Content-Type: application/octet-stream\r\nanki-sync: {\"v\":11,\"k\":");
    afv_sink_jstr(&f.sink, s->hkey, strlen(s->hkey));
    afv_sink_puts(&f.sink, ",\"c\":");
    afv_sink_jstr(&f.sink, s->client, strlen(s->client));
    afv_sink_puts(&f.sink, ",\"s\":");
    afv_sink_jstr(&f.sink, s->skey, strlen(s->skey));
    afv_sink_puts(&f.sink, "}\r\n");
    if (f.sink.err)
        return AFV_E_SYNC_TOO_LARGE;
    afv_http_init(&s->http, s->stream);
    rc = afv_http_request(&s->http, "POST", s->host, s->port, s->tls ? 443 : 80, path, extra,
                          raw_len >= 0 ? (int64_t)afv_zstdw_frame_size((uint64_t)raw_len) : AFV_HTTP_CHUNKED);
    memset(extra, 0, sizeof(extra)); /* (the host key) */
    if (rc)
        return net_error(s, rc);
    memset(&s->http_sink, 0, sizeof(s->http_sink));
    s->http_sink.write = http_sink_write;
    s->http_sink.ud = s;
    afv_zstdw_init(&s->zw, &s->http_sink);
    s->body = s->zw.sink;
    s->body.ud = &s->zw;
    s->requests++;
    return 0;
}

static int req_end(AfvSync *s)
{
    int rc;
    /* (the body's sink is a copy of the writer's: its error and count are carried back) */
    s->zw.sink.err = s->body.err;
    s->zw.sink.bytes = s->body.bytes;
    if (s->body.err)
        return s->body.err == AFV_E_SYNC_TOO_LARGE || s->body.err < -120 ? s->body.err : net_error(s, s->body.err);
    if ((rc = afv_zstdw_finish(&s->zw)) || (rc = afv_http_finish_request(&s->http)))
        return net_error(s, rc);
    return 0;
}

static int body_source(void *ud, void *buf, size_t cap)
{
    AfvSync *s = (AfvSync *)ud;
    int k = afv_http_read(&s->http, buf, cap);
    if (k > 0)
        s->recv_bytes += (uint64_t)k;
    return k;
}

/* A redirect's Location as the new endpoint (rslib meta_with_redirect: only for meta). */
static int take_redirect(AfvSync *s)
{
    char loc[AFV_HTTP_LOCATION_MAX];
    int rc;
    memcpy(loc, s->http.location, sizeof(loc));
    if (!loc[0]) {
        say(s, "The server moved the account but did not say where.");
        return AFV_E_SYNC_SERVER;
    }
    if ((rc = afv_sync_set_endpoint(s, loc)) != 0)
        return rc;
    s->endpoint_changed = 1;
    slog(s, "sync: the server moved the account to another endpoint (308)");
    return RC_REDIRECT;
}

/* The response's status and headers; 200: its zstd body opened (zstd) or not. */
static int resp_start(AfvSync *s, int zstd, int redirect_ok)
{
    int rc = afv_http_response(&s->http), status;
    if (rc)
        return net_error(s, rc);
    status = s->last_status = s->http.status;
    if (status != 200) {
        int drain = afv_http_drain(&s->http, ERROR_BODY_MAX);
        if (drain || !afv_http_reusable(&s->http))
            afv_sync_disconnect(s);
        else
            s->last_ms = now_ms(s);
        slog(s, "sync: HTTP %d", status);
        if (status == 308 && redirect_ok)
            return take_redirect(s);
        if (status == 403) {
            say(s, "The server refused the sign-in: check the user name and password, or sign in again.");
            return AFV_E_SYNC_AUTH;
        }
        if (status == 501)
            say(s, "The server does not support this sync version (HTTP 501).");
        else if (status == 413)
            say(s, "The server refused the upload as too large (HTTP 413).");
        else if (status == 409)
            say(s, "Another sync of this account was running: try again (HTTP 409).");
        else if (status >= 500)
            say(s, "The server failed (HTTP %d): try again later.", status);
        else
            say(s, "The server refused the request (HTTP %d).", status);
        return AFV_E_SYNC_SERVER;
    }
    if (zstd && (rc = afv_zstdr_open(&s->zr, s->a, body_source, s))) {
        afv_sync_disconnect(s);
        if (rc == AFV_E_SYNC_TOO_LARGE)
            say(s, "The server's reply needs more memory than the Vita has for it (a zstd window over %u MiB).",
                1u << (AFV_ZSTD_WINDOW_LOG_MAX - 20));
        return rc == AFV_E_OOM || rc == AFV_E_SYNC_TOO_LARGE ? AFV_E_SYNC_TOO_LARGE : net_error(s, rc);
    }
    if (zstd && s->zr.workspace > s->zstd_workspace_peak)
        s->zstd_workspace_peak = s->zr.workspace;
    return 0;
}

/* The response read to its end: its zstd frame ended and its size is anki-original-size. */
static int resp_end(AfvSync *s, int zstd)
{
    int rc = 0;
    if (zstd) {
        uint8_t rest[64];
        int k = afv_zstdr_read(&s->zr, rest, sizeof(rest));
        if (k != 0 || (s->http.original_size >= 0 && (uint64_t)s->http.original_size != s->zr.out_total))
            rc = AFV_E_HTTP;
        afv_zstdr_close(&s->zr);
    }
    if (!rc && afv_http_drain(&s->http, 0))
        rc = AFV_E_HTTP;
    if (rc || !afv_http_reusable(&s->http))
        afv_sync_disconnect(s);
    else
        s->last_ms = now_ms(s);
    return rc ? net_error(s, rc) : 0;
}

typedef int (*BodyFn)(AfvSync *s, AfvSink *out, void *ud);
typedef int (*RespFn)(AfvSync *s, AfvJp *p, void *ud);

/* One JSON request and its JSON response, parsed by resp through a string buffer of str_cap. */
static int call(AfvSync *s, const char *method, BodyFn body, void *bud, RespFn resp, void *rud, size_t str_cap,
                int redirect_ok)
{
    size_t mark = afv_arena_mark(s->a);
    uint8_t *in;
    char *str;
    AfvJp p;
    int rc = req_start(s, method, -1);
    if (!rc) {
        if (body)
            rc = body(s, &s->body, bud);
        else
            afv_sink_puts(&s->body, "{}"); /* rslib EmptyInput */
        if (!rc)
            rc = req_end(s);
    }
    if (!rc)
        rc = resp_start(s, 1, redirect_ok);
    if (rc) {
        if (rc != RC_REDIRECT)
            slog(s, "sync: %s: the request failed (%d, HTTP %d, %s connection)", method, rc, s->http.status,
                 s->conn_reused ? "a reused" : "a new");
        if (rc != RC_REDIRECT && rc != AFV_E_SYNC_AUTH && rc != AFV_E_SYNC_SERVER)
            afv_sync_disconnect(s);
        return rc;
    }
    in = (uint8_t *)afv_arena_alloc(s->a, JP_IN);
    str = (char *)afv_arena_alloc(s->a, str_cap);
    if (!in || !str) {
        afv_zstdr_close(&s->zr);
        afv_sync_disconnect(s);
        afv_arena_release(s->a, mark);
        say(s, "Not enough memory for the server's reply.");
        return AFV_E_SYNC_TOO_LARGE;
    }
    afv_jp_init(&p, afv_zstdr_source, &s->zr, in, JP_IN, str, str_cap);
    rc = resp(s, &p, rud);
    if (!rc && afv_jp_next(&p) != AFV_JP_EOF)
        rc = p.err ? p.err : AFV_E_HTTP;
    if (rc)
        slog(s, "sync: %s: its reply failed (%d at byte %llu)", method, rc, (unsigned long long)p.offset);
    if (rc) {
        afv_zstdr_close(&s->zr);
        afv_sync_disconnect(s);
        if (rc == AFV_E_PARSE || rc == AFV_E_TOO_LARGE) {
            if (rc == AFV_E_TOO_LARGE)
                say(s, "A value in the server's reply is over the Vita's limit.");
            rc = rc == AFV_E_TOO_LARGE ? AFV_E_SYNC_TOO_LARGE : AFV_E_HTTP;
        }
        if (rc == AFV_E_HTTP)
            say(s, "The server's reply was not one this understands.");
    } else {
        rc = resp_end(s, 1);
    }
    afv_arena_release(s->a, mark);
    return rc;
}

/* ---------------- JSON helpers ---------------- */

static int expect(AfvJp *p, AfvJpTok want)
{
    return afv_jp_next(p) == want ? 0 : (p->err ? p->err : AFV_E_HTTP);
}

static int read_int(AfvJp *p, int64_t *v)
{
    AfvJpTok t = afv_jp_next(p);
    if (t != AFV_JP_NUM)
        return p->err ? p->err : AFV_E_HTTP;
    if (afv_jp_int(p, v) == 0)
        return 0;
    { /* a fraction (an old client's 2500.0): cut toward zero */
        char *dot = strchr(p->str, '.');
        if (dot && !strpbrk(p->str, "eE")) {
            *dot = '\0';
            return afv_jp_int(p, v) ? AFV_E_HTTP : 0;
        }
    }
    return AFV_E_HTTP;
}

/* ---------------- sign-in ---------------- */

typedef struct {
    const char *user, *password;
} Login;

static int login_body(AfvSync *s, AfvSink *out, void *ud)
{
    const Login *l = (const Login *)ud;
    (void)s;
    afv_sink_puts(out, "{\"u\":");
    afv_sink_jstr(out, l->user, strlen(l->user));
    afv_sink_puts(out, ",\"p\":");
    afv_sink_jstr(out, l->password, strlen(l->password));
    return afv_sink_puts(out, "}");
}

static int login_resp(AfvSync *s, AfvJp *p, void *ud)
{
    int got = 0, rc;
    (void)ud;
    if ((rc = expect(p, AFV_JP_OBJ)))
        return rc;
    for (;;) {
        AfvJpTok t = afv_jp_next(p);
        if (t == AFV_JP_OBJ_END)
            break;
        if (t != AFV_JP_KEY)
            return AFV_E_HTTP;
        if (afv_jp_str_is(p, "key")) {
            if (afv_jp_next(p) != AFV_JP_STR || p->trunc || !p->str_len || p->str_len >= sizeof(s->hkey))
                return AFV_E_HTTP;
            memcpy(s->hkey, p->str, p->str_len + 1);
            memset(p->str, 0, p->str_len);
            got = 1;
        } else if (afv_jp_skip(p)) {
            return AFV_E_HTTP;
        }
    }
    return got ? 0 : AFV_E_HTTP;
}

static void wipe(volatile uint8_t *p, size_t n)
{
    while (n--)
        *p++ = 0;
}

int afv_sync_login(AfvSync *s, const char *user, const char *password)
{
    Login l = {user, password};
    int rc;
    s->hkey[0] = '\0';
    afv_sync_new_session(s);
    progress(s, AFV_SYNC_P_SIGN_IN, 0, 0);
    rc = call(s, "sync/hostKey", login_body, &l, login_resp, NULL, 512, 0);
    /* the password's bytes went through these buffers: none of them keeps it */
    wipe(s->zw.block, sizeof(s->zw.block));
    wipe(s->http.out, sizeof(s->http.out));
    wipe(s->http.in, sizeof(s->http.in));
    if (s->tls_buf)
        wipe(s->tls_buf, AFV_TLS_IOBUF);
    if (s->tls)
        afv_sync_disconnect(s); /* (its TLS state held the record's keys and bytes) */
    if (!rc)
        slog(s, "sync: signed in");
    else
        slog(s, "sync: sign-in failed (%d)", rc);
    return rc;
}

/* ---------------- meta and the decision ---------------- */

typedef struct {
    int64_t mod, scm, usn, ts, media_usn;
    int cont, empty;
    char msg[AFV_SYNC_MSG_MAX];
} Meta;

static int meta_body(AfvSync *s, AfvSink *out, void *ud)
{
    (void)ud;
    afv_sink_puts(out, "{\"v\":11,\"cv\":");
    afv_sink_jstr(out, s->client, strlen(s->client));
    return afv_sink_puts(out, "}");
}

static int meta_resp(AfvSync *s, AfvJp *p, void *ud)
{
    Meta *m = (Meta *)ud;
    int rc, seen = 0;
    (void)s;
    if ((rc = expect(p, AFV_JP_OBJ)))
        return rc;
    m->cont = 1;
    for (;;) {
        AfvJpTok t = afv_jp_next(p);
        int64_t v;
        if (t == AFV_JP_OBJ_END)
            break;
        if (t != AFV_JP_KEY)
            return AFV_E_HTTP;
        if (afv_jp_str_is(p, "mod") || afv_jp_str_is(p, "scm") || afv_jp_str_is(p, "usn") || afv_jp_str_is(p, "ts") ||
            afv_jp_str_is(p, "media_usn") || afv_jp_str_is(p, "mediaUsn")) {
            char k = p->str[0] == 'm' && p->str[1] == 'o' ? 'o' : p->str[0];
            if ((rc = read_int(p, &v)))
                return rc;
            if (k == 'o')
                m->mod = v, seen |= 1;
            else if (k == 's')
                m->scm = v, seen |= 2;
            else if (k == 'u')
                m->usn = v, seen |= 4;
            else if (k == 't')
                m->ts = v, seen |= 8;
            else
                m->media_usn = v;
        } else if (afv_jp_str_is(p, "cont") || afv_jp_str_is(p, "empty")) {
            int is_cont = p->str[0] == 'c';
            t = afv_jp_next(p);
            if (t != AFV_JP_TRUE && t != AFV_JP_FALSE)
                return AFV_E_HTTP;
            if (is_cont)
                m->cont = t == AFV_JP_TRUE;
            else
                m->empty = t == AFV_JP_TRUE;
        } else if (afv_jp_str_is(p, "msg")) {
            t = afv_jp_next(p);
            if (t == AFV_JP_STR) {
                size_t n = p->str_len < sizeof(m->msg) - 1 ? p->str_len : sizeof(m->msg) - 1;
                memcpy(m->msg, p->str, n);
                m->msg[n] = '\0';
            } else if (afv_jp_finish_value(p, t)) {
                return AFV_E_HTTP;
            }
        } else if (afv_jp_skip(p)) {
            return AFV_E_HTTP;
        }
    }
    return seen == 15 ? 0 : AFV_E_HTTP;
}

int afv_sync_meta(AfvSync *s, const AfvColMeta *local, AfvSyncState *st)
{
    Meta m;
    int64_t now;
    int rc;
    memset(st, 0, sizeof(*st));
    memset(&m, 0, sizeof(m));
    progress(s, AFV_SYNC_P_CHECK, 0, 0);
    rc = call(s, "sync/meta", meta_body, NULL, meta_resp, &m, JP_STR, 1);
    if (rc == RC_REDIRECT) { /* once: rslib meta_with_redirect */
        memset(&m, 0, sizeof(m));
        rc = call(s, "sync/meta", meta_body, NULL, meta_resp, &m, JP_STR, 0);
    }
    if (rc)
        return rc;
    memcpy(st->server_message, m.msg, sizeof(st->server_message));
    if (!m.cont) { /* rslib: should_continue false, the server's message */
        say(s, "The server stopped the sync: %s", m.msg[0] ? m.msg : "(no reason given)");
        return AFV_E_SYNC_SERVER;
    }
    now = s->net->unix_time(s->net->ud);
    if (m.ts - now > 300 || now - m.ts > 300) { /* rslib: ClockIncorrect beyond 5 minutes */
        int64_t off = (m.ts > now ? m.ts - now : now - m.ts) / 60;
        say(s, "The Vita's clock is %lld minutes %s the server's: set the date and time in Settings.",
            (long long)off, m.ts > now ? "behind" : "ahead of");
        return AFV_E_SYNC_CLOCK;
    }
    st->server_usn = m.usn;
    st->server_mod = m.mod;
    st->server_scm = m.scm;
    st->server_media_usn = m.media_usn;
    st->server_empty = m.empty;
    if (!local) {
        /* no collection on the Vita yet: a new, empty one, whose only sync is a download */
        st->required = AFV_SYNC_REQ_FULL;
        st->download_ok = 1;
        st->upload_ok = 0;
    } else {
        st->local_usn = local->usn;
        st->local_is_newer = local->mod > m.mod;
        if (m.mod == local->mod) {
            st->required = AFV_SYNC_REQ_NONE;
        } else if (m.scm != local->scm) { /* rslib compared_to_remote */
            st->required = AFV_SYNC_REQ_FULL;
            st->upload_ok = !local->empty || m.empty;
            st->download_ok = !m.empty || local->empty;
        } else {
            st->required = AFV_SYNC_REQ_NORMAL;
        }
    }
    slog(s, "sync: meta: %s%s%s", st->required == AFV_SYNC_REQ_NONE ? "no changes"
                                  : st->required == AFV_SYNC_REQ_NORMAL ? "normal sync" : "full sync required",
         st->required == AFV_SYNC_REQ_FULL && st->upload_ok ? ", upload allowed" : "",
         st->required == AFV_SYNC_REQ_FULL && st->download_ok ? ", download allowed" : "");
    return 0;
}

/* ---------------- the full sync ---------------- */

static void path_with(char *out, size_t cap, const char *path, const char *suffix)
{
    afv_snprintf(out, cap, "%s%s", path, suffix);
}

static void dir_of(char *out, size_t cap, const char *path)
{
    const char *slash = strrchr(path, '/');
    size_t n = slash ? (size_t)(slash - path) : 0;
    if (n >= cap)
        n = cap - 1;
    memcpy(out, path, n);
    out[n] = '\0';
}

/* <col>.new, verified, in place of <col>: the old journal removed, the old file kept as <col>.old
 * until the new one has its name. */
static int swap_in(const AfvSyncFs *fs, const char *col)
{
    char nw[AFV_COL_PATH_MAX + 8], old[AFV_COL_PATH_MAX + 8], jr[AFV_COL_PATH_MAX + 16], dir[AFV_COL_PATH_MAX];
    uint64_t size;
    int rc;
    path_with(nw, sizeof(nw), col, ".new");
    path_with(old, sizeof(old), col, ".old");
    path_with(jr, sizeof(jr), col, "-journal");
    dir_of(dir, sizeof(dir), col);
    /* the old collection's journal is no journal of the new one */
    if ((rc = fs->remove(fs->ud, jr)))
        return rc;
    if (fs->size(fs->ud, col, &size) == 0) {
        if (fs->size(fs->ud, old, &size) == 0 && (rc = fs->remove(fs->ud, old)))
            return rc;
        if ((rc = fs->rename(fs->ud, col, old)))
            return rc;
    }
    if ((rc = fs->rename(fs->ud, nw, col)))
        return rc;
    if ((rc = fs->sync(fs->ud, dir)))
        return rc;
    return fs->remove(fs->ud, old);
}

int afv_sync_recover(const AfvSyncFs *fs, const char *col_path)
{
    char part[AFV_COL_PATH_MAX + 8], nw[AFV_COL_PATH_MAX + 8], old[AFV_COL_PATH_MAX + 8];
    uint64_t size;
    int rc;
    path_with(part, sizeof(part), col_path, ".part");
    path_with(nw, sizeof(nw), col_path, ".new");
    path_with(old, sizeof(old), col_path, ".old");
    if ((rc = fs->remove(fs->ud, part)))
        return rc;
    if (fs->size(fs->ud, nw, &size) == 0) /* verified, not yet in place: finish the swap */
        return swap_in(fs, col_path);
    if (fs->size(fs->ud, col_path, &size) != 0 && fs->size(fs->ud, old, &size) == 0)
        return fs->rename(fs->ud, old, col_path); /* stopped between the two renames */
    if (fs->size(fs->ud, old, &size) == 0)
        return fs->remove(fs->ud, old);
    return 0;
}

int afv_sync_full_download(AfvSync *s, const char *col_path)
{
    const AfvSyncFs *fs = s->fs;
    char part[AFV_COL_PATH_MAX + 8], nw[AFV_COL_PATH_MAX + 8], path[AFV_SYNC_URL_MAX + 32], why[160];
    char head[64], body[512];
    size_t mark = afv_arena_mark(s->a);
    uint8_t *buf;
    void *fh = NULL;
    uint64_t total = 0, expect_len;
    Fixed f;
    int rc, n;
    path_with(part, sizeof(part), col_path, ".part");
    path_with(nw, sizeof(nw), col_path, ".new");
    if ((rc = afv_sync_recover(fs, col_path)) || (rc = fs->remove(fs->ud, nw)))
        goto local_error;
    afv_sync_new_session(s);
    progress(s, AFV_SYNC_P_DOWNLOAD, 0, 0);
    /* version 10's multipart request (rslib request/multipart.rs): the server answers with its
     * collection as schema 11, uncompressed */
    fixed_init(&f, body, sizeof(body));
    afv_sink_puts(&f.sink, "--" BOUNDARY "\r\nContent-Disposition: form-data; name=\"c\"\r\n\r\n0\r\n--" BOUNDARY
                           "\r\nContent-Disposition: form-data; name=\"k\"\r\n\r\n");
    afv_sink_puts(&f.sink, s->hkey);
    afv_sink_puts(&f.sink, "\r\n--" BOUNDARY "\r\nContent-Disposition: form-data; name=\"s\"\r\n\r\n");
    afv_sink_puts(&f.sink, s->skey);
    afv_sink_puts(&f.sink, "\r\n--" BOUNDARY "--\r\n");
    if (f.sink.err || strpbrk(s->hkey, "\r\n"))
        return AFV_E_SYNC_TOO_LARGE;
    if ((rc = conn_open(s)))
        return rc;
    afv_snprintf(path, sizeof(path), "%ssync/download", s->prefix);
    afv_http_init(&s->http, s->stream);
    rc = afv_http_request(&s->http, "POST", s->host, s->port, s->tls ? 443 : 80, path,
                          "Content-Type: multipart/form-data; boundary=" BOUNDARY "\r\n", (int64_t)f.len);
    if (!rc)
        rc = afv_http_write(&s->http, body, f.len);
    memset(body, 0, sizeof(body)); /* (the host key) */
    if (!rc)
        rc = afv_http_finish_request(&s->http);
    if (rc) {
        afv_sync_disconnect(s);
        return net_error(s, rc);
    }
    s->requests++;
    if ((rc = resp_start(s, 0, 0)))
        return rc;
    expect_len = s->http.content_length > 0 ? (uint64_t)s->http.content_length : 0;
    if (!(buf = (uint8_t *)afv_arena_alloc(s->a, FILE_BUF))) {
        afv_sync_disconnect(s);
        return AFV_E_SYNC_TOO_LARGE;
    }
    if ((rc = fs->open(fs->ud, part, 'w', &fh)))
        goto local_error;
    while ((n = afv_http_read(&s->http, buf, FILE_BUF)) > 0) {
        if (total < sizeof(head))
            memcpy(head + total, buf, (size_t)n < sizeof(head) - total ? (size_t)n : sizeof(head) - total);
        total += (uint64_t)n;
        s->recv_bytes += (uint64_t)n;
        if ((rc = fs->write(fs->ud, fh, buf, (size_t)n)))
            break;
        progress(s, AFV_SYNC_P_DOWNLOAD, total, expect_len);
        if (stopped(s)) {
            rc = AFV_E_CANCELLED;
            break;
        }
    }
    if (n < 0 && !rc)
        rc = net_error(s, n);
    {
        int k = fs->close(fs->ud, fh, !rc);
        if (!rc && k)
            rc = k;
    }
    if (rc) {
        afv_sync_disconnect(s);
        fs->remove(fs->ud, part);
        afv_arena_release(s->a, mark);
        if (rc == AFV_E_SYNC_LOCAL)
            say(s, "Could not write the downloaded collection (memory card full?).");
        return rc;
    }
    if ((rc = resp_end(s, 0)))
        goto fail_part;
    if (total < 100 || memcmp(head, "SQLite format 3", 16)) {
        say(s, "The server sent something that is not a collection.");
        rc = AFV_E_HTTP;
        goto fail_part;
    }
    slog(s, "sync: full download: %llu bytes; checking it", (unsigned long long)total);
    /* rslib full_download: opened with an integrity check before it replaces the collection */
    if ((rc = afv_col_verify_file(part, s->a, why, sizeof(why)))) {
        slog(s, "sync: the downloaded collection did not verify: %s", why);
        say(s, "The downloaded collection failed its check; the Vita's collection is unchanged.");
        goto fail_part;
    }
    if ((rc = fs->rename(fs->ud, part, nw)) || (rc = swap_in(fs, col_path)))
        goto local_error;
    afv_arena_release(s->a, mark);
    slog(s, "sync: full download done");
    return 0;
fail_part:
    fs->remove(fs->ud, part);
    afv_arena_release(s->a, mark);
    return rc;
local_error:
    afv_arena_release(s->a, mark);
    say(s, "Could not replace the Vita's collection's files (memory card?).");
    return rc < 0 ? rc : AFV_E_SYNC_LOCAL;
}

static int upload_resp_text(AfvSync *s, char *text, size_t cap)
{
    size_t n = 0;
    for (;;) {
        int k = afv_zstdr_read(&s->zr, text + n, cap - 1 - n);
        if (k < 0)
            return k;
        if (k == 0)
            break;
        n += (size_t)k;
        if (n >= cap - 1)
            return AFV_E_HTTP;
    }
    text[n] = '\0';
    return 0;
}

int afv_sync_full_upload(AfvSync *s, AfvCol *col, const AfvSyncState *st)
{
    const AfvSyncFs *fs = s->fs;
    size_t mark = afv_arena_mark(s->a);
    uint8_t *buf;
    uint64_t size = 0, sent = 0;
    void *fh = NULL;
    char text[256];
    int rc, n;
    if (!st->upload_ok) { /* rslib meta.rs: never an empty upload over a non-empty server */
        say(s, "The Vita's collection is empty and the server's is not: only a download is allowed.");
        return AFV_E_SYNC_STATE;
    }
    afv_sync_new_session(s);
    progress(s, AFV_SYNC_P_UPLOAD, 0, 0);
    if ((rc = afv_col_before_upload(col, s->a, (int64_t)s->net->unix_time(s->net->ud) * 1000))) {
        say(s, "Could not prepare the Vita's collection for the upload.");
        return rc;
    }
    if ((rc = fs->size(fs->ud, col->path, &size)) || !size) {
        say(s, "Could not read the Vita's collection.");
        return AFV_E_SYNC_LOCAL;
    }
    if (!(buf = (uint8_t *)afv_arena_alloc(s->a, FILE_BUF)))
        return AFV_E_SYNC_TOO_LARGE;
    if ((rc = fs->open(fs->ud, col->path, 'r', &fh))) {
        afv_arena_release(s->a, mark);
        return AFV_E_SYNC_LOCAL;
    }
    rc = req_start(s, "sync/upload", (int64_t)size);
    while (!rc && (n = fs->read(fs->ud, fh, buf, FILE_BUF)) != 0) {
        if (n < 0 || sent + (uint64_t)n > size) {
            rc = AFV_E_SYNC_LOCAL; /* (the file changed under the upload) */
            break;
        }
        if ((rc = afv_sink_put(&s->body, buf, (size_t)n)))
            break;
        sent += (uint64_t)n;
        progress(s, AFV_SYNC_P_UPLOAD, sent, size);
        if (stopped(s))
            rc = AFV_E_CANCELLED;
    }
    fs->close(fs->ud, fh, 0);
    if (!rc && sent != size)
        rc = AFV_E_SYNC_LOCAL;
    if (!rc)
        rc = req_end(s);
    if (!rc)
        rc = resp_start(s, 1, 0);
    if (!rc) {
        rc = upload_resp_text(s, text, sizeof(text));
        if (!rc)
            rc = resp_end(s, 1);
        else
            afv_sync_disconnect(s);
        if (!rc && strcmp(text, "OK")) {
            slog(s, "sync: the server refused the upload");
            say(s, "The server refused the upload: %s", text);
            rc = AFV_E_SYNC_SERVER;
        }
    } else {
        afv_sync_disconnect(s);
        if (rc == AFV_E_SYNC_LOCAL)
            say(s, "Could not read the Vita's collection.");
    }
    afv_arena_release(s->a, mark);
    if (!rc)
        slog(s, "sync: full upload done: %llu bytes", (unsigned long long)size);
    return rc;
}

/* ---------------- the normal sync (rslib collection/normal.rs and its steps) ---------------- */

typedef struct {
    AfvCol *col;
    const AfvSyncState *st;
    int64_t *decks; /* the server's deck graves, removed from col.decks after its reply */
    int n_decks, cap_decks;
    int64_t removed;
} Normal;

static int start_body(AfvSync *s, AfvSink *out, void *ud)
{
    const Normal *nm = (const Normal *)ud;
    (void)s;
    afv_sink_puts(out, "{\"minUsn\":");
    afv_sink_i64(out, nm->st->local_usn);
    afv_sink_puts(out, nm->st->local_is_newer ? ",\"lnewer\":true" : ",\"lnewer\":false");
    return afv_sink_puts(out, ",\"graves\":null}");
}

/* The server's graves (rslib Graves: {"cards", "decks", "notes"}), applied as they come. */
static int start_resp(AfvSync *s, AfvJp *p, void *ud)
{
    Normal *nm = (Normal *)ud;
    int rc;
    if ((rc = expect(p, AFV_JP_OBJ)))
        return rc;
    for (;;) {
        AfvJpTok t = afv_jp_next(p);
        int kind;
        if (t == AFV_JP_OBJ_END)
            return 0;
        if (t != AFV_JP_KEY)
            return AFV_E_HTTP;
        kind = afv_jp_str_is(p, "cards") ? AFV_GRAVE_CARD : afv_jp_str_is(p, "notes") ? AFV_GRAVE_NOTE
               : afv_jp_str_is(p, "decks") ? AFV_GRAVE_DECK : -1;
        if (kind < 0) {
            if (afv_jp_skip(p))
                return AFV_E_HTTP;
            continue;
        }
        if ((t = afv_jp_next(p)) == AFV_JP_NULL)
            continue;
        if (t != AFV_JP_ARR)
            return AFV_E_HTTP;
        for (;;) {
            int64_t id;
            t = afv_jp_next(p);
            if (t == AFV_JP_ARR_END)
                break;
            if (t == AFV_JP_STR || t == AFV_JP_NUM) { /* (old AnkiMobile: ids as strings) */
                if (afv_jp_int(p, &id))
                    return AFV_E_HTTP;
            } else {
                return AFV_E_HTTP;
            }
            if ((rc = afv_col_apply_grave(nm->col, kind, id, nm->st->server_usn)))
                return rc;
            if (kind == AFV_GRAVE_DECK) {
                if (nm->n_decks >= nm->cap_decks)
                    return AFV_E_SYNC_TOO_LARGE;
                nm->decks[nm->n_decks++] = id;
            }
            nm->removed++;
        }
    }
    (void)s;
}

static int null_resp(AfvSync *s, AfvJp *p, void *ud)
{
    AfvJpTok t = afv_jp_next(p);
    (void)s, (void)ud;
    return t == AFV_JP_NULL ? 0 : afv_jp_finish_value(p, t) ? AFV_E_HTTP : 0;
}

/* Our graves, in chunks of 250 (rslib Graves::take_chunk). */
typedef struct {
    AfvSync *s;
    int64_t ids[3][AFV_SYNC_CHUNK];
    int n[3], total;
    int rc;
} Graves;

static int graves_body(AfvSync *s, AfvSink *out, void *ud)
{
    Graves *g = (Graves *)ud;
    static const char *const names[3] = {"cards", "notes", "decks"};
    (void)s;
    afv_sink_puts(out, "{\"chunk\":{");
    for (int k = 0; k < 3; k++) {
        afv_sink_puts(out, k ? ",\"" : "\"");
        afv_sink_puts(out, names[k]);
        afv_sink_puts(out, "\":[");
        for (int i = 0; i < g->n[k]; i++) {
            if (i)
                afv_sink_put(out, ",", 1);
            afv_sink_i64(out, g->ids[k][i]);
        }
        afv_sink_put(out, "]", 1);
    }
    return afv_sink_puts(out, "}}");
}

static int graves_send(Graves *g)
{
    int rc;
    if (!g->total)
        return 0;
    rc = call(g->s, "sync/applyGraves", graves_body, g, null_resp, NULL, JP_STR, 0);
    g->n[0] = g->n[1] = g->n[2] = g->total = 0;
    return rc;
}

static int grave_one(void *ud, int kind, int64_t id)
{
    Graves *g = (Graves *)ud;
    int k = kind == AFV_GRAVE_CARD ? 0 : kind == AFV_GRAVE_NOTE ? 1 : kind == AFV_GRAVE_DECK ? 2 : -1;
    if (k < 0)
        return 0;
    g->ids[k][g->n[k]++] = id;
    if (++g->total == AFV_SYNC_CHUNK && (g->rc = graves_send(g)))
        return g->rc;
    return 0;
}

/* applyChanges: our pending note types, decks, deck options and tags (and, when the Vita's
 * collection is newer, its config and crt); the server's, staged then merged. */
static int changes_body(AfvSync *s, AfvSink *out, void *ud)
{
    Normal *nm = (Normal *)ud;
    int n, rc;
    afv_sink_puts(out, "{\"changes\":{\"models\":[");
    if ((rc = afv_col_pending_objects(nm->col, s->a, AFV_COL_NOTETYPES, nm->st->server_usn, out, &n)))
        return rc;
    afv_sink_puts(out, "],\"decks\":[[");
    if ((rc = afv_col_pending_objects(nm->col, s->a, AFV_COL_DECKS, nm->st->server_usn, out, &n)))
        return rc;
    afv_sink_puts(out, "],[");
    if ((rc = afv_col_pending_objects(nm->col, s->a, AFV_COL_DCONF, nm->st->server_usn, out, &n)))
        return rc;
    afv_sink_puts(out, "]],\"tags\":[");
    if ((rc = afv_col_pending_tags(nm->col, s->a, nm->st->server_usn, out, &n)))
        return rc;
    afv_sink_put(out, "]", 1);
    if (nm->st->local_is_newer) { /* rslib local_unchunked_changes: config and crt */
        int64_t crt = 0;
        afv_sink_puts(out, ",\"conf\":");
        if ((rc = afv_col_config(nm->col, out, &crt)))
            return rc;
        afv_sink_puts(out, ",\"crt\":");
        afv_sink_i64(out, crt);
    }
    return afv_sink_puts(out, "}}");
}

typedef struct {
    Normal *nm;
    int has_conf; /* the server's config, staged */
    int64_t crt;
    int objects;
} Changes;

/* Each element of an array of objects: copied raw and staged. */
static int stage_array(AfvSync *s, AfvJp *p, AfvCol *col, int kind, int *count)
{
    AfvJpTok t = afv_jp_next(p);
    int rc, more;
    if (t == AFV_JP_NULL)
        return 0;
    if (t != AFV_JP_ARR)
        return AFV_E_HTTP;
    while ((more = afv_jp_array_next(p)) == 1) {
        size_t mark = afv_arena_mark(s->a);
        AfvArenaSink r;
        afv_arena_sink_init(&r, s->a, AFV_COL_ROW_MAX);
        if ((rc = afv_jp_copy(p, &r.sink))) {
            afv_arena_release(s->a, mark);
            return r.sink.err ? r.sink.err : AFV_E_HTTP;
        }
        if (!r.len || r.data[0] != '{') {
            afv_arena_release(s->a, mark);
            return AFV_E_HTTP;
        }
        rc = afv_col_stage_object(col, s->a, kind, (const char *)r.data, r.len);
        afv_arena_release(s->a, mark);
        if (rc)
            return rc;
        (*count)++;
    }
    return more < 0 ? AFV_E_HTTP : 0;
}

static int changes_resp(AfvSync *s, AfvJp *p, void *ud)
{
    Changes *ch = (Changes *)ud;
    AfvCol *col = ch->nm->col;
    int rc;
    if ((rc = expect(p, AFV_JP_OBJ)))
        return rc;
    for (;;) {
        AfvJpTok t = afv_jp_next(p);
        if (t == AFV_JP_OBJ_END)
            return 0;
        if (t != AFV_JP_KEY)
            return AFV_E_HTTP;
        if (afv_jp_str_is(p, "models")) {
            if ((rc = stage_array(s, p, col, AFV_COL_NOTETYPES, &ch->objects)))
                return rc;
        } else if (afv_jp_str_is(p, "decks")) { /* [decks, deck options] (rslib DecksAndConfig) */
            if ((rc = expect(p, AFV_JP_ARR)) || (rc = stage_array(s, p, col, AFV_COL_DECKS, &ch->objects)) ||
                (rc = stage_array(s, p, col, AFV_COL_DCONF, &ch->objects)) || (rc = expect(p, AFV_JP_ARR_END)))
                return rc;
        } else if (afv_jp_str_is(p, "tags")) {
            if ((t = afv_jp_next(p)) == AFV_JP_NULL)
                continue;
            if (t != AFV_JP_ARR)
                return AFV_E_HTTP;
            while ((t = afv_jp_next(p)) == AFV_JP_STR) {
                if (p->trunc)
                    return AFV_E_SYNC_TOO_LARGE;
                if ((rc = afv_col_stage_tag(col, p->str)))
                    return rc;
                ch->objects++;
            }
            if (t != AFV_JP_ARR_END)
                return AFV_E_HTTP;
        } else if (afv_jp_str_is(p, "conf")) {
            size_t mark = afv_arena_mark(s->a);
            AfvArenaSink r;
            afv_arena_sink_init(&r, s->a, AFV_COL_ROW_MAX);
            if ((rc = afv_jp_copy(p, &r.sink)))
                return r.sink.err ? r.sink.err : AFV_E_HTTP;
            if (!(r.len == 4 && !memcmp(r.data, "null", 4))) {
                if (!r.len || r.data[0] != '{')
                    return AFV_E_HTTP;
                if ((rc = afv_col_stage_conf(col, (const char *)r.data, r.len)))
                    return rc;
                ch->has_conf = 1;
            }
            afv_arena_release(s->a, mark);
        } else if (afv_jp_str_is(p, "crt")) {
            if ((t = afv_jp_next(p)) == AFV_JP_NULL)
                continue;
            if (t != AFV_JP_NUM || afv_jp_int(p, &ch->crt))
                return AFV_E_HTTP;
        } else if (afv_jp_skip(p)) {
            return AFV_E_HTTP;
        }
    }
}

/* The server's chunks (rslib Chunk: {"done", "revlog", "cards", "notes"}), applied as they come. */
typedef struct {
    Normal *nm;
    int done;
    int64_t rows;
} Chunk;

static int read_str_copy(AfvSync *s, AfvJp *p, char **out)
{
    AfvJpTok t = afv_jp_next(p);
    if (t != AFV_JP_STR)
        return p->err ? p->err : AFV_E_HTTP;
    if (p->trunc)
        return AFV_E_SYNC_TOO_LARGE;
    if (!(*out = afv_arena_strndup(s->a, p->str, p->str_len)))
        return AFV_E_SYNC_TOO_LARGE;
    return 0;
}

static int chunk_rows(AfvSync *s, AfvJp *p, Chunk *ch, int which)
{
    AfvJpTok t = afv_jp_next(p);
    AfvCol *col = ch->nm->col;
    int rc;
    if (t == AFV_JP_NULL)
        return 0;
    if (t != AFV_JP_ARR)
        return AFV_E_HTTP;
    for (;;) {
        size_t mark = afv_arena_mark(s->a);
        t = afv_jp_next(p);
        if (t == AFV_JP_ARR_END)
            return 0;
        if (t != AFV_JP_ARR) /* (rows are tuples: rslib Serialize_tuple) */
            return AFV_E_HTTP;
        if (which == 0) { /* revlog: id, cid, usn, ease, ivl, lastIvl, factor, time, type */
            int64_t v[9];
            for (int i = 0; i < 9; i++)
                if ((rc = read_int(p, &v[i])))
                    return rc;
            rc = afv_col_put_revlog(col, v);
        } else if (which == 1) { /* cards: 17 numbers and data */
            int64_t v[17];
            char *data;
            for (int i = 0; i < 17; i++)
                if ((rc = read_int(p, &v[i])))
                    return rc;
            if ((rc = read_str_copy(s, p, &data)))
                return rc;
            rc = afv_col_put_card(col, v, data);
        } else { /* notes: id, guid, mid, mod, usn, tags, flds, sfld, csum, flags, data */
            int64_t id, mid, mod, usn, flags = 0;
            char *guid, *tags, *flds, *data = NULL;
            size_t flds_len;
            if ((rc = read_int(p, &id)) || (rc = read_str_copy(s, p, &guid)) || (rc = read_int(p, &mid)) ||
                (rc = read_int(p, &mod)) || (rc = read_int(p, &usn)) || (rc = read_str_copy(s, p, &tags)))
                return rc;
            if ((rc = read_str_copy(s, p, &flds)))
                return rc;
            flds_len = strlen(flds);
            /* sfld and csum (empty: the receiver computes them), flags, data */
            for (int i = 0; i < 2; i++)
                if ((rc = afv_jp_skip(p)))
                    return AFV_E_HTTP;
            if ((rc = read_int(p, &flags)) || (rc = read_str_copy(s, p, &data)))
                return rc;
            rc = afv_col_put_note(col, s->a, id, guid, mid, mod, usn, tags, flds, flds_len, flags, data);
        }
        if (rc)
            return rc;
        if ((rc = expect(p, AFV_JP_ARR_END)))
            return rc;
        afv_arena_release(s->a, mark);
        ch->rows++;
    }
}

static int chunk_resp(AfvSync *s, AfvJp *p, void *ud)
{
    Chunk *ch = (Chunk *)ud;
    int rc;
    if ((rc = expect(p, AFV_JP_OBJ)))
        return rc;
    for (;;) {
        AfvJpTok t = afv_jp_next(p);
        if (t == AFV_JP_OBJ_END)
            return 0;
        if (t != AFV_JP_KEY)
            return AFV_E_HTTP;
        if (afv_jp_str_is(p, "done")) {
            t = afv_jp_next(p);
            if (t != AFV_JP_TRUE && t != AFV_JP_FALSE)
                return AFV_E_HTTP;
            ch->done = t == AFV_JP_TRUE;
        } else if (afv_jp_str_is(p, "revlog") || afv_jp_str_is(p, "cards") || afv_jp_str_is(p, "notes")) {
            int which = p->str[0] == 'r' ? 0 : p->str[0] == 'c' ? 1 : 2;
            if ((rc = chunk_rows(s, p, ch, which)))
                return rc;
        } else if (afv_jp_skip(p)) {
            return AFV_E_HTTP;
        }
        if (stopped(s))
            return AFV_E_CANCELLED;
    }
}

/* Our chunks: pending revlog, cards and notes, 250 rows a chunk (rslib get_chunk). */
typedef struct {
    Normal *nm;
    int rows, done;
} Out;

static int apply_chunk_body(AfvSync *s, AfvSink *out, void *ud)
{
    Out *o = (Out *)ud;
    AfvCol *col = o->nm->col;
    int64_t usn = o->nm->st->server_usn;
    int n[3] = {0, 0, 0}, rc;
    (void)s;
    afv_sink_puts(out, "{\"chunk\":{\"revlog\":[");
    if ((rc = afv_col_pending_chunk(col, "revlog", usn, AFV_SYNC_CHUNK, out, &n[0])))
        return rc;
    afv_sink_puts(out, "],\"cards\":[");
    if ((rc = afv_col_pending_chunk(col, "cards", usn, AFV_SYNC_CHUNK - n[0], out, &n[1])))
        return rc;
    afv_sink_puts(out, "],\"notes\":[");
    if ((rc = afv_col_pending_chunk(col, "notes", usn, AFV_SYNC_CHUNK - n[0] - n[1], out, &n[2])))
        return rc;
    o->rows = n[0] + n[1] + n[2];
    o->done = o->rows < AFV_SYNC_CHUNK; /* rslib: limit left over: done */
    afv_sink_puts(out, "],\"done\":");
    afv_sink_puts(out, o->done ? "true" : "false");
    return afv_sink_puts(out, "}}");
}

/* sanityCheck2 */
typedef struct {
    AfvColCounts k;
    int ok, got;
} Sanity;

static int sanity_body(AfvSync *s, AfvSink *out, void *ud)
{
    const Sanity *sn = (const Sanity *)ud;
    const AfvColCounts *k = &sn->k;
    int64_t v[7] = {k->cards, k->notes, k->revlog, k->graves, k->notetypes, k->decks, k->deck_config};
    (void)s;
    afv_sink_puts(out, "{\"client\":[[0,0,0]"); /* rslib SanityCheckCounts: due counts are not compared */
    for (int i = 0; i < 7; i++) {
        afv_sink_put(out, ",", 1);
        afv_sink_i64(out, v[i]);
    }
    return afv_sink_puts(out, "]}");
}

static int sanity_resp(AfvSync *s, AfvJp *p, void *ud)
{
    Sanity *sn = (Sanity *)ud;
    int rc;
    (void)s;
    if ((rc = expect(p, AFV_JP_OBJ)))
        return rc;
    for (;;) {
        AfvJpTok t = afv_jp_next(p);
        if (t == AFV_JP_OBJ_END)
            return sn->got ? 0 : AFV_E_HTTP;
        if (t != AFV_JP_KEY)
            return AFV_E_HTTP;
        if (afv_jp_str_is(p, "status")) {
            if (afv_jp_next(p) != AFV_JP_STR)
                return AFV_E_HTTP;
            sn->ok = afv_jp_str_is(p, "ok");
            sn->got = 1;
        } else if (afv_jp_skip(p)) {
            return AFV_E_HTTP;
        }
    }
}

static int finish_resp(AfvSync *s, AfvJp *p, void *ud)
{
    (void)s;
    return read_int(p, (int64_t *)ud);
}

static int abort_quietly(AfvSync *s)
{
    char saved[AFV_SYNC_MSG_MAX];
    int rc;
    memcpy(saved, s->msg, sizeof(saved));
    s->msg[0] = '\0';
    rc = call(s, "sync/abort", NULL, NULL, null_resp, NULL, JP_STR, 0);
    memcpy(s->msg, saved, sizeof(saved));
    return rc;
}

int afv_sync_normal(AfvSync *s, AfvCol *col, const AfvSyncState *st)
{
    size_t mark = afv_arena_mark(s->a);
    Normal nm;
    Graves *g;
    Changes ch;
    Chunk ck;
    Out out;
    Sanity sn;
    int64_t server_mtime = 0;
    int rc, sanity_failed = 0;
    if (st->required != AFV_SYNC_REQ_NORMAL)
        return AFV_E_SYNC_STATE;
    memset(&nm, 0, sizeof(nm));
    nm.col = col;
    nm.st = st;
    nm.cap_decks = 4096;
    nm.decks = (int64_t *)afv_arena_alloc(s->a, sizeof(int64_t) * (size_t)nm.cap_decks);
    g = (Graves *)afv_arena_zalloc(s->a, sizeof(*g));
    if (!nm.decks || !g)
        return AFV_E_SYNC_TOO_LARGE;
    g->s = s;
    afv_sync_new_session(s);
    progress(s, AFV_SYNC_P_SYNC, 0, 0);
    if ((rc = afv_col_begin(col))) {
        say(s, "Could not open the Vita's collection for writing.");
        afv_arena_release(s->a, mark);
        return rc;
    }
    /* start: the server's graves; then ours */
    rc = call(s, "sync/start", start_body, &nm, start_resp, &nm, JP_STR, 0);
    if (!rc)
        rc = afv_col_remove_decks(col, s->a, nm.decks, nm.n_decks);
    if (!rc && !(rc = afv_col_pending_graves(col, st->server_usn, grave_one, g)))
        rc = graves_send(g);
    if (!rc && g->rc)
        rc = g->rc;
    slog(s, "sync: start: %lld removed on the server", (long long)nm.removed);
    /* applyChanges */
    memset(&ch, 0, sizeof(ch));
    ch.nm = &nm;
    if (!rc)
        rc = afv_col_stage_begin(col);
    if (!rc) {
        rc = call(s, "sync/applyChanges", changes_body, &nm, changes_resp, &ch, JP_STR, 0);
        if (!rc)
            rc = afv_col_merge_staged(col, s->a, st->server_usn, s->net->unix_time(s->net->ud), ch.crt);
        afv_col_stage_end(col);
        slog(s, "sync: changes: %d from the server%s", ch.objects, ch.has_conf ? " and its config" : "");
    }
    /* the server's chunks */
    memset(&ck, 0, sizeof(ck));
    ck.nm = &nm;
    if (!rc)
        rc = afv_col_load_notetypes(col, s->a);
    while (!rc && !ck.done) {
        rc = call(s, "sync/chunk", NULL, NULL, chunk_resp, &ck, AFV_SYNC_FIELD_MAX + 64, 0);
        progress(s, AFV_SYNC_P_SYNC, (uint64_t)ck.rows, 0);
    }
    if (!rc)
        slog(s, "sync: %lld rows from the server", (long long)ck.rows);
    /* ours */
    memset(&out, 0, sizeof(out));
    out.nm = &nm;
    {
        int64_t sent = 0;
        while (!rc) {
            rc = call(s, "sync/applyChunk", apply_chunk_body, &out, null_resp, NULL, JP_STR, 0);
            sent += out.rows;
            progress(s, AFV_SYNC_P_SYNC, (uint64_t)(ck.rows + sent), 0);
            if (out.done)
                break;
        }
        if (!rc)
            slog(s, "sync: %lld rows to the server", (long long)sent);
    }
    /* sanityCheck2 */
    memset(&sn, 0, sizeof(sn));
    if (!rc)
        rc = afv_col_counts(col, s->a, &sn.k);
    if (!rc)
        rc = call(s, "sync/sanityCheck2", sanity_body, &sn, sanity_resp, &sn, JP_STR, 0);
    if (!rc && !sn.ok) {
        slog(s, "sync: the sanity check failed: the next sync is a full one");
        say(s, "The Vita's and the server's collections disagree: the next sync must be a full one.");
        sanity_failed = 1;
        rc = AFV_E_SYNC_STATE;
    }
    /* finish */
    if (!rc)
        rc = call(s, "sync/finish", NULL, NULL, finish_resp, &server_mtime, JP_STR, 0);
    if (!rc)
        rc = afv_col_finish(col, server_mtime, st->server_usn);
    if (!rc)
        rc = afv_col_commit(col);
    if (rc) {
        afv_col_rollback(col);
        if (rc != AFV_E_SYNC_AUTH)
            abort_quietly(s); /* rslib: the server's transaction rolled back too */
        if (sanity_failed) /* rslib: set_schema_modified after the rollback */
            afv_col_set_schema_modified(col, (int64_t)s->net->unix_time(s->net->ud) * 1000);
        if (rc == AFV_E_SYNC_LOCAL || rc == AFV_E_SYNC_TOO_LARGE)
            slog(s, "sync: local collection: %s", col->err);
        say(s, "The sync stopped; nothing was changed on the Vita.");
    } else {
        slog(s, "sync: normal sync done");
    }
    afv_arena_release(s->a, mark);
    return rc;
}

size_t afv_sync_work_bytes(void)
{
    /* a chunk's response: zstd's workspace for a 4 MiB window (4,325,900 B with zstd 1.5.7),
     * the parser's window and a note's fields; or the col row's rewrite; plus the staging and
     * the note types' table */
    return (size_t)6 * 1024 * 1024 + 512 * 1024;
}

/* ---------------- for src/core/media.c ---------------- */

int afv_sync_call(AfvSync *s, const char *method, AfvSyncBodyFn body, void *bud, AfvSyncRespFn resp, void *rud,
                  size_t str_cap)
{
    return call(s, method, body, bud, resp, rud, str_cap, 0);
}

int afv_sync_req_start(AfvSync *s, const char *method, int64_t raw_len)
{
    return req_start(s, method, raw_len);
}

int afv_sync_req_end(AfvSync *s)
{
    return req_end(s);
}

int afv_sync_resp_start(AfvSync *s)
{
    int rc = resp_start(s, 1, 0);
    if (rc && rc != AFV_E_SYNC_AUTH && rc != AFV_E_SYNC_SERVER)
        afv_sync_disconnect(s);
    return rc;
}

int afv_sync_resp_end(AfvSync *s)
{
    return resp_end(s, 1);
}

void afv_sync_log(AfvSync *s, const char *fmt, ...)
{
    char line[200];
    va_list ap;
    if (!s->log)
        return;
    va_start(ap, fmt);
    afv_vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    s->log(s->log_ud, line);
}

void afv_sync_say(AfvSync *s, const char *fmt, ...)
{
    va_list ap;
    if (s->msg[0])
        return;
    va_start(ap, fmt);
    afv_vsnprintf(s->msg, sizeof(s->msg), fmt, ap);
    va_end(ap);
}

void afv_sync_progress(AfvSync *s, int stage, uint64_t done, uint64_t total)
{
    progress(s, stage, done, total);
}

int afv_sync_stopped(AfvSync *s)
{
    return stopped(s);
}
