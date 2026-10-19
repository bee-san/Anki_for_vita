/* A bounded HTTP/1.1 client for the Anki sync protocol (docs/engine.md): one request at a
 * time on a stream (src/core/netio.h: TCP, or TLS over it), kept alive for the next while the server
 * allows. A request's body has a Content-Length known in advance, or is sent chunked. A
 * response's status line and headers must fit AFV_HTTP_HEAD_MAX bytes; its body is framed by
 * Content-Length, chunked transfer coding or the end of the connection, and read as a stream
 * through the caller's buffer. Redirects are reported (status and Location), never followed. */
#ifndef AFV_HTTP_H
#define AFV_HTTP_H

#include <stddef.h>
#include <stdint.h>

#include "netio.h"

#define AFV_HTTP_HEAD_MAX 16384  /* the response's status line and headers, and the read buffer */
#define AFV_HTTP_OUT_MAX 4096    /* writes are coalesced up to this */
#define AFV_HTTP_LOCATION_MAX 512
#define AFV_HTTP_CHUNKED (-1)    /* afv_http_request's body length: chunked */

typedef struct {
    AfvStream *s;
    uint8_t in[AFV_HTTP_HEAD_MAX];
    size_t in_pos, in_len;
    uint8_t out[AFV_HTTP_OUT_MAX];
    size_t out_len;
    /* the request */
    int chunked_out;
    int64_t out_left;          /* body bytes still promised by Content-Length */
    /* the response */
    int status;
    int http11;                /* the server's version is 1.1 */
    int64_t content_length;    /* -1: none */
    int chunked;
    int until_close;           /* the body ends with the connection */
    int conn_close;            /* the server closes after this response */
    uint64_t chunk_left;
    int body_done;
    uint64_t body_read;
    int64_t original_size;     /* anki-original-size, -1 when absent */
    char location[AFV_HTTP_LOCATION_MAX];
    int err;                   /* the first error (sticky) */
} AfvHttp;

void afv_http_init(AfvHttp *h, AfvStream *s);
/* Sends the request line and headers: method path on host (port shown when not the scheme's
 * default_port), extra ("Name: value\r\n"... or NULL), and a body of body_len bytes
 * (0: none, AFV_HTTP_CHUNKED: chunked). */
int afv_http_request(AfvHttp *h, const char *method, const char *host, int port, int default_port,
                     const char *path, const char *extra, int64_t body_len);
/* The request's body (exactly body_len bytes in all, or any amount when chunked). */
int afv_http_write(AfvHttp *h, const void *p, size_t n);
/* Ends the request (the last chunk) and flushes it. */
int afv_http_finish_request(AfvHttp *h);
/* Reads the response's status line and headers (interim 1xx responses skipped). */
int afv_http_response(AfvHttp *h);
/* Body bytes into p (at most n): > 0, 0 at the body's end, or < 0. */
int afv_http_read(AfvHttp *h, void *p, size_t n);
/* Reads and drops the rest of the body, at most max bytes (AFV_E_HTTP beyond). */
int afv_http_drain(AfvHttp *h, uint64_t max);
/* 1 when the connection can carry the next request: the body read to its end, HTTP/1.1, no
 * "Connection: close" and nothing received after it. */
int afv_http_reusable(const AfvHttp *h);

#endif
