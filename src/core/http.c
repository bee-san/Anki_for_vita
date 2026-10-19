#include "http.h"

#include <string.h>

#include "errors.h"
#include "port.h"

#define MAX_CHUNK ((uint64_t)1 << 40) /* a chunk size line above this is malformed */
#define MAX_TRAILER_LINES 32

int afv_stream_send_all(AfvStream *s, const void *p, size_t n)
{
    const uint8_t *b = (const uint8_t *)p;
    while (n) {
        int k = s->send(s->ctx, b, n);
        if (k <= 0)
            return k < 0 ? k : AFV_E_NET;
        if ((size_t)k > n)
            return AFV_E_NET;
        b += k;
        n -= (size_t)k;
    }
    return 0;
}

void afv_http_init(AfvHttp *h, AfvStream *s)
{
    memset(h, 0, sizeof(*h));
    h->s = s;
    h->content_length = -1;
    h->original_size = -1;
}

static int fail(AfvHttp *h, int rc)
{
    if (!h->err)
        h->err = rc;
    return h->err;
}

/* ---------------- the request ---------------- */

static int flush_out(AfvHttp *h)
{
    int rc;
    if (!h->out_len)
        return 0;
    rc = afv_stream_send_all(h->s, h->out, h->out_len);
    h->out_len = 0;
    return rc < 0 ? fail(h, rc) : 0;
}

static int put(AfvHttp *h, const void *p, size_t n)
{
    const uint8_t *b = (const uint8_t *)p;
    if (h->err)
        return h->err;
    if (n >= sizeof(h->out)) { /* a large piece goes out directly */
        int rc = flush_out(h);
        if (rc < 0)
            return rc;
        rc = afv_stream_send_all(h->s, b, n);
        return rc < 0 ? fail(h, rc) : 0;
    }
    if (h->out_len + n > sizeof(h->out) && flush_out(h) < 0)
        return h->err;
    memcpy(h->out + h->out_len, b, n);
    h->out_len += n;
    return 0;
}

static int puts_(AfvHttp *h, const char *s)
{
    return put(h, s, strlen(s));
}

/* A header value or request target: no control characters (no header injection). */
static int clean(const char *s)
{
    for (; *s; s++)
        if ((unsigned char)*s < 0x20 || *s == 0x7F)
            return 0;
    return 1;
}

int afv_http_request(AfvHttp *h, const char *method, const char *host, int port, int default_port,
                     const char *path, const char *extra, int64_t body_len)
{
    char line[96];
    AfvStream *s = h->s;
    afv_http_init(h, s);
    if (!clean(method) || !clean(host) || !clean(path) || path[0] != '/' || port <= 0 || port > 65535 ||
        (body_len < 0 && body_len != AFV_HTTP_CHUNKED))
        return fail(h, AFV_E_HTTP);
    puts_(h, method);
    puts_(h, " ");
    puts_(h, path);
    puts_(h, " HTTP/1.1\r\nHost: ");
    puts_(h, host);
    if (port != default_port) {
        afv_snprintf(line, sizeof(line), ":%d", port);
        puts_(h, line);
    }
    puts_(h, "\r\n");
    if (extra)
        puts_(h, extra);
    if (body_len == AFV_HTTP_CHUNKED) {
        puts_(h, "Transfer-Encoding: chunked\r\n");
        h->chunked_out = 1;
    } else if (body_len > 0 || !strcmp(method, "POST")) {
        /* (a decimal without printf's %lld: newlib's support for it is not something to rely on) */
        char d[24];
        int n = 0;
        uint64_t v = (uint64_t)body_len;
        do {
            d[n++] = (char)('0' + (int)(v % 10u));
            v /= 10u;
        } while (v);
        puts_(h, "Content-Length: ");
        while (n)
            put(h, &d[--n], 1);
        puts_(h, "\r\n");
        h->out_left = body_len;
    }
    puts_(h, "\r\n");
    return h->err;
}

int afv_http_write(AfvHttp *h, const void *p, size_t n)
{
    if (h->err)
        return h->err;
    if (!n)
        return 0;
    if (h->chunked_out) {
        char size[20];
        afv_snprintf(size, sizeof(size), "%lx\r\n", (unsigned long)n);
        puts_(h, size);
        put(h, p, n);
        return puts_(h, "\r\n");
    }
    if ((uint64_t)h->out_left < n) /* more than the Content-Length promised */
        return fail(h, AFV_E_HTTP);
    h->out_left -= (int64_t)n;
    return put(h, p, n);
}

int afv_http_finish_request(AfvHttp *h)
{
    if (h->err)
        return h->err;
    if (h->chunked_out)
        puts_(h, "0\r\n\r\n");
    else if (h->out_left)
        return fail(h, AFV_E_HTTP); /* fewer bytes than promised */
    return flush_out(h);
}

/* ---------------- the response ---------------- */

/* More input into in[] (compacted first): > 0, 0 at the end of the stream, < 0. */
static int fill(AfvHttp *h)
{
    int k;
    if (h->in_pos) {
        memmove(h->in, h->in + h->in_pos, h->in_len - h->in_pos);
        h->in_len -= h->in_pos;
        h->in_pos = 0;
    }
    if (h->in_len == sizeof(h->in))
        return fail(h, AFV_E_HTTP);
    k = h->s->recv(h->s->ctx, h->in + h->in_len, sizeof(h->in) - h->in_len);
    if (k < 0)
        return fail(h, k);
    h->in_len += (size_t)k;
    return k;
}

/* The next line (CRLF or LF ended, the end removed) in in[], NUL-terminated in place: its start
 * and length, or < 0 (no line within the buffer, or the stream ended first). */
static int read_line(AfvHttp *h, char **line, size_t *len)
{
    for (;;) {
        uint8_t *start = h->in + h->in_pos;
        uint8_t *nl = (uint8_t *)memchr(start, '\n', h->in_len - h->in_pos);
        int k;
        if (nl) {
            size_t n = (size_t)(nl - start);
            if (n && start[n - 1] == '\r')
                n--;
            start[n] = '\0';
            for (size_t i = 0; i < n; i++)
                if (start[i] == '\0')
                    return fail(h, AFV_E_HTTP);
            h->in_pos = (size_t)(nl - h->in) + 1;
            *line = (char *)start;
            *len = n;
            return 0;
        }
        if ((k = fill(h)) < 0)
            return k;
        if (k == 0)
            return fail(h, AFV_E_HTTP);
    }
}

static int lower(int c)
{
    return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

static int name_is(const char *a, size_t n, const char *b)
{
    size_t i;
    for (i = 0; i < n && b[i]; i++)
        if (lower((unsigned char)a[i]) != b[i])
            return 0;
    return i == n && !b[i];
}

/* A decimal of at most 18 digits: its value, or -1. */
static int64_t decimal(const char *s, size_t n)
{
    int64_t v = 0;
    if (!n || n > 18)
        return -1;
    for (size_t i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9')
            return -1;
        v = v * 10 + (s[i] - '0');
    }
    return v;
}

/* value, trimmed of spaces and tabs */
static void trim(char **v, size_t *n)
{
    while (*n && (**v == ' ' || **v == '\t'))
        (*v)++, (*n)--;
    while (*n && ((*v)[*n - 1] == ' ' || (*v)[*n - 1] == '\t'))
        (*n)--;
}

/* Does the comma-separated list hold token t (case-insensitive)? */
static int list_has(const char *v, size_t n, const char *t)
{
    size_t i = 0;
    while (i < n) {
        size_t j = i;
        char *item;
        size_t len;
        while (j < n && v[j] != ',')
            j++;
        item = (char *)v + i;
        len = j - i;
        trim(&item, &len);
        if (name_is(item, len, t))
            return 1;
        i = j + 1;
    }
    return 0;
}

static int header(AfvHttp *h, char *line, size_t len, int *te_seen, int *cl_seen)
{
    char *colon = (char *)memchr(line, ':', len), *v;
    size_t n, vn;
    if (!colon || colon == line || line[0] == ' ' || line[0] == '\t') /* (no obsolete line folding) */
        return fail(h, AFV_E_HTTP);
    n = (size_t)(colon - line);
    for (size_t i = 0; i < n; i++)
        if (line[i] == ' ' || line[i] == '\t')
            return fail(h, AFV_E_HTTP); /* whitespace before the colon (RFC 9112 5.1) */
    v = colon + 1;
    vn = len - n - 1;
    trim(&v, &vn);
    if (name_is(line, n, "content-length")) {
        int64_t cl = decimal(v, vn);
        if (cl < 0 || (*cl_seen && cl != h->content_length))
            return fail(h, AFV_E_HTTP);
        h->content_length = cl;
        *cl_seen = 1;
    } else if (name_is(line, n, "transfer-encoding")) {
        /* only "chunked", alone: another coding is not one this client reads */
        if (*te_seen || !name_is(v, vn, "chunked"))
            return fail(h, AFV_E_HTTP);
        h->chunked = 1;
        *te_seen = 1;
    } else if (name_is(line, n, "connection")) {
        if (list_has(v, vn, "close"))
            h->conn_close = 1;
    } else if (name_is(line, n, "anki-original-size")) {
        if ((h->original_size = decimal(v, vn)) < 0)
            return fail(h, AFV_E_HTTP);
    } else if (name_is(line, n, "location")) {
        if (vn >= sizeof(h->location))
            return fail(h, AFV_E_HTTP);
        memcpy(h->location, v, vn);
        h->location[vn] = '\0';
    }
    return 0;
}

int afv_http_response(AfvHttp *h)
{
    for (;;) { /* interim 1xx responses are skipped */
        char *line;
        size_t len;
        int te = 0, cl = 0, lines = 0;
        int64_t status;
        if (h->err)
            return h->err;
        if (read_line(h, &line, &len) < 0)
            return h->err;
        if (len < 12 || memcmp(line, "HTTP/1.", 7) || (line[7] != '0' && line[7] != '1') || line[8] != ' ' ||
            (len > 12 && line[12] != ' ') || (status = decimal(line + 9, 3)) < 100 || status > 599)
            return fail(h, AFV_E_HTTP);
        h->status = (int)status;
        h->http11 = line[7] == '1';
        h->content_length = -1;
        h->chunked = h->conn_close = 0;
        h->original_size = -1;
        h->location[0] = '\0';
        for (;;) {
            if (read_line(h, &line, &len) < 0)
                return h->err;
            if (!len)
                break;
            if (++lines > 100 || header(h, line, len, &te, &cl) < 0)
                return fail(h, AFV_E_HTTP);
        }
        if (h->status >= 200)
            break;
    }
    if (h->chunked && h->content_length >= 0)
        return fail(h, AFV_E_HTTP); /* both: refused, as a framing that could be read two ways */
    if (!h->http11)
        h->conn_close = 1;
    h->chunk_left = 0;
    h->body_read = 0;
    h->body_done = 0;
    h->until_close = 0;
    if (h->status == 204 || h->status == 304 || (!h->chunked && h->content_length == 0))
        h->body_done = 1;
    else if (!h->chunked && h->content_length < 0)
        h->until_close = h->conn_close = 1;
    return 0;
}

/* Up to n bytes of the raw stream after the headers: buffered first. */
static int raw_read(AfvHttp *h, void *p, size_t n)
{
    size_t have = h->in_len - h->in_pos;
    int k;
    if (have) {
        if (have > n)
            have = n;
        memcpy(p, h->in + h->in_pos, have);
        h->in_pos += have;
        return (int)have;
    }
    if (n > 0x40000000u)
        n = 0x40000000u;
    k = h->s->recv(h->s->ctx, p, n);
    return k < 0 ? fail(h, k) : k;
}

static int chunk_size(AfvHttp *h)
{
    char *line;
    size_t len;
    uint64_t v = 0;
    size_t i = 0;
    if (read_line(h, &line, &len) < 0)
        return h->err;
    for (; i < len; i++) {
        int c = line[i], d;
        if (c >= '0' && c <= '9')
            d = c - '0';
        else if (lower(c) >= 'a' && lower(c) <= 'f')
            d = lower(c) - 'a' + 10;
        else
            break;
        v = v << 4 | (uint64_t)d;
        if (v > MAX_CHUNK)
            return fail(h, AFV_E_HTTP);
    }
    /* a size, then nothing or chunk extensions (";name=value", ignored) */
    if (!i || (i < len && line[i] != ';' && line[i] != ' ' && line[i] != '\t'))
        return fail(h, AFV_E_HTTP);
    h->chunk_left = v;
    if (!v) { /* the last chunk: the trailer section up to its empty line */
        for (int k = 0;; k++) {
            if (k > MAX_TRAILER_LINES || read_line(h, &line, &len) < 0)
                return fail(h, AFV_E_HTTP);
            if (!len)
                break;
        }
        h->body_done = 1;
    }
    return 0;
}

int afv_http_read(AfvHttp *h, void *p, size_t n)
{
    int k;
    if (h->err)
        return h->err;
    if (h->body_done || !n)
        return 0;
    if (h->chunked) {
        if (!h->chunk_left) {
            if (chunk_size(h) < 0)
                return h->err;
            if (h->body_done)
                return 0;
        }
        if (n > h->chunk_left)
            n = (size_t)h->chunk_left;
        if ((k = raw_read(h, p, n)) <= 0)
            return k < 0 ? k : fail(h, AFV_E_HTTP); /* the connection ended inside a chunk */
        h->chunk_left -= (uint64_t)k;
        if (!h->chunk_left) { /* the chunk's CRLF */
            char *line;
            size_t len;
            if (read_line(h, &line, &len) < 0 || len)
                return fail(h, AFV_E_HTTP);
        }
    } else if (h->until_close) {
        if ((k = raw_read(h, p, n)) < 0)
            return k;
        if (!k) {
            h->body_done = 1;
            return 0;
        }
    } else {
        uint64_t left = (uint64_t)h->content_length - h->body_read;
        if (n > left)
            n = (size_t)left;
        if ((k = raw_read(h, p, n)) <= 0)
            return k < 0 ? k : fail(h, AFV_E_HTTP); /* fewer bytes than the Content-Length */
        if ((uint64_t)k == left)
            h->body_done = 1;
    }
    h->body_read += (uint64_t)k;
    return k;
}

int afv_http_drain(AfvHttp *h, uint64_t max)
{
    uint8_t buf[512];
    uint64_t total = 0;
    for (;;) {
        int k = afv_http_read(h, buf, sizeof(buf));
        if (k < 0)
            return k;
        if (!k)
            return 0;
        total += (uint64_t)k;
        if (total > max)
            return fail(h, AFV_E_HTTP);
    }
}

int afv_http_reusable(const AfvHttp *h)
{
    return !h->err && h->body_done && h->http11 && !h->conn_close && !h->until_close && h->in_pos == h->in_len;
}
