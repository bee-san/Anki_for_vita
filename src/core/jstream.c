#include "jstream.h"

#include <string.h>

#include "arena.h"
#include "errors.h"

/* ---------------- the sink ---------------- */

int afv_sink_put(AfvSink *s, const void *p, size_t n)
{
    if (s->err)
        return s->err;
    if (!n)
        return 0;
    if (s->write) {
        int rc = s->write(s->ud, p, n);
        if (rc < 0)
            return s->err = rc;
    }
    s->bytes += n;
    return 0;
}

static int arena_sink_write(void *ud, const void *p, size_t n)
{
    AfvArenaSink *s = (AfvArenaSink *)ud;
    if (n > s->max - s->len)
        return AFV_E_SYNC_TOO_LARGE;
    if (s->len + n > s->cap) {
        size_t want = (s->len + n + 16383u) & ~(size_t)16383u;
        if (want > s->max)
            want = s->max;
        if (!s->data) {
            if (!(s->data = (uint8_t *)afv_arena_alloc(s->a, want)))
                return AFV_E_SYNC_TOO_LARGE;
        } else if (afv_arena_extend_last(s->a, s->data, s->cap, want) < 0) {
            return AFV_E_SYNC_TOO_LARGE;
        }
        s->cap = want;
    }
    memcpy(s->data + s->len, p, n);
    s->len += n;
    return 0;
}

void afv_arena_sink_init(AfvArenaSink *s, AfvArena *a, size_t max)
{
    memset(s, 0, sizeof(*s));
    s->sink.write = arena_sink_write;
    s->sink.ud = s;
    s->a = a;
    s->max = max;
}

int afv_sink_puts(AfvSink *s, const char *str)
{
    return afv_sink_put(s, str, strlen(str));
}

int afv_sink_i64(AfvSink *s, int64_t v)
{
    char d[24];
    int n = 0;
    uint64_t u = v < 0 ? 0u - (uint64_t)v : (uint64_t)v;
    do {
        d[n++] = (char)('0' + (int)(u % 10u));
        u /= 10u;
    } while (u);
    if (v < 0)
        d[n++] = '-';
    for (int i = 0; i < n / 2; i++) {
        char t = d[i];
        d[i] = d[n - 1 - i];
        d[n - 1 - i] = t;
    }
    return afv_sink_put(s, d, (size_t)n);
}

int afv_sink_jstr(AfvSink *s, const char *p, size_t n)
{
    static const char hex[] = "0123456789abcdef";
    size_t run = 0;
    afv_sink_put(s, "\"", 1);
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)p[i];
        char esc[6];
        size_t k = 0;
        if (c == '"' || c == '\\') {
            esc[0] = '\\';
            esc[1] = (char)c;
            k = 2;
        } else if (c < 0x20) {
            esc[0] = '\\';
            k = 2;
            switch (c) {
            case '\n': esc[1] = 'n'; break;
            case '\r': esc[1] = 'r'; break;
            case '\t': esc[1] = 't'; break;
            case '\b': esc[1] = 'b'; break;
            case '\f': esc[1] = 'f'; break;
            default:
                memcpy(esc, "\\u00", 4);
                esc[4] = hex[c >> 4];
                esc[5] = hex[c & 15];
                k = 6;
            }
        }
        if (k) {
            afv_sink_put(s, p + i - run, run);
            run = 0;
            afv_sink_put(s, esc, k);
        } else {
            run++;
        }
    }
    afv_sink_put(s, p + n - run, run);
    return afv_sink_put(s, "\"", 1);
}

/* ---------------- the parser ---------------- */

enum { ST_VALUE, ST_VALUE_OR_END, ST_KEY, ST_KEY_OR_END, ST_AFTER, ST_DONE };
enum { PEEK_EOF = -1, PEEK_ERR = -2 };

void afv_jp_init(AfvJp *p, int (*read)(void *ud, void *buf, size_t cap), void *ud, uint8_t *in, size_t in_cap,
                 char *str, size_t str_cap)
{
    memset(p, 0, sizeof(*p));
    p->read = read;
    p->ud = ud;
    p->in = in;
    p->in_cap = in_cap;
    p->str = str;
    p->str_cap = str_cap;
    p->state = ST_VALUE;
    if (str_cap)
        str[0] = '\0';
}

void afv_jp_init_mem(AfvJp *p, const void *data, size_t len, char *str, size_t str_cap)
{
    afv_jp_init(p, NULL, NULL, (uint8_t *)(uintptr_t)data, len, str, str_cap);
    p->len = len;
    p->eof = 1;
}

static int set_err(AfvJp *p, int rc)
{
    if (!p->err)
        p->err = rc;
    return AFV_JP_ERROR;
}

/* the copy: the bytes consumed since a mark go to the sink */
static int flush_copy(AfvJp *p, size_t mark, size_t end)
{
    if (p->copy && end > mark && afv_sink_put(p->copy, p->in + mark, end - mark) < 0)
        return set_err(p, p->copy->err);
    return 0;
}

static int peek(AfvJp *p, size_t *mark)
{
    if (p->pos < p->len)
        return p->in[p->pos];
    if (p->err)
        return PEEK_ERR;
    if (p->eof || !p->read)
        return PEEK_EOF;
    /* the window is used up: what the copy holds of it goes out first */
    if (flush_copy(p, *mark, p->len) < 0)
        return PEEK_ERR;
    *mark = 0;
    p->pos = p->len = 0;
    for (;;) {
        int k = p->read(p->ud, p->in, p->in_cap);
        if (k < 0) {
            set_err(p, k);
            return PEEK_ERR;
        }
        if (k == 0) {
            p->eof = 1;
            return PEEK_EOF;
        }
        if ((size_t)k > p->in_cap) {
            set_err(p, AFV_E_PARSE);
            return PEEK_ERR;
        }
        p->len = (size_t)k;
        return p->in[0];
    }
}

#define TAKE(p) ((p)->pos++, (p)->offset++)

static int skip_ws(AfvJp *p, size_t *mark)
{
    for (;;) {
        int c = peek(p, mark);
        if (c != ' ' && c != '\t' && c != '\n' && c != '\r')
            return c;
        TAKE(p);
    }
}

static void str_putc(AfvJp *p, unsigned char c)
{
    if (p->str_len + 1 < p->str_cap)
        p->str[p->str_len++] = (char)c;
    else
        p->trunc = 1;
}

static void str_utf8(AfvJp *p, uint32_t u)
{
    if (u < 0x80) {
        str_putc(p, (unsigned char)u);
    } else if (u < 0x800) {
        str_putc(p, (unsigned char)(0xC0 | u >> 6));
        str_putc(p, (unsigned char)(0x80 | (u & 0x3F)));
    } else if (u < 0x10000) {
        str_putc(p, (unsigned char)(0xE0 | u >> 12));
        str_putc(p, (unsigned char)(0x80 | (u >> 6 & 0x3F)));
        str_putc(p, (unsigned char)(0x80 | (u & 0x3F)));
    } else {
        str_putc(p, (unsigned char)(0xF0 | u >> 18));
        str_putc(p, (unsigned char)(0x80 | (u >> 12 & 0x3F)));
        str_putc(p, (unsigned char)(0x80 | (u >> 6 & 0x3F)));
        str_putc(p, (unsigned char)(0x80 | (u & 0x3F)));
    }
}

static int hex4(AfvJp *p, size_t *mark, uint32_t *out)
{
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) {
        int c = peek(p, mark), d;
        if (c >= '0' && c <= '9')
            d = c - '0';
        else if (c >= 'a' && c <= 'f')
            d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F')
            d = c - 'A' + 10;
        else
            return set_err(p, AFV_E_PARSE);
        TAKE(p);
        v = v << 4 | (uint32_t)d;
    }
    *out = v;
    return 0;
}

/* A string (its opening quote is next) into str. */
static int string(AfvJp *p, size_t *mark)
{
    uint32_t pending_high = 0;
    TAKE(p); /* " */
    p->str_len = 0;
    p->trunc = 0;
    for (;;) {
        int c;
        /* a run of plain bytes at once */
        while (p->pos < p->len) {
            unsigned char b = p->in[p->pos];
            if (b == '"' || b == '\\' || b < 0x20)
                break;
            if (pending_high) {
                str_utf8(p, 0xFFFD); /* a lone high surrogate */
                pending_high = 0;
            }
            if (p->str_len + 1 < p->str_cap)
                p->str[p->str_len++] = (char)b;
            else
                p->trunc = 1;
            TAKE(p);
        }
        c = peek(p, mark);
        if (c < 0)
            return set_err(p, AFV_E_PARSE); /* the input ends inside a string */
        if (c == '"') {
            TAKE(p);
            p->tok_end = p->offset;
            if (pending_high)
                str_utf8(p, 0xFFFD);
            p->str[p->str_len] = '\0';
            return 0;
        }
        if (c < 0x20)
            return set_err(p, AFV_E_PARSE); /* an unescaped control character */
        if (c == '\\') {
            uint32_t u;
            TAKE(p);
            c = peek(p, mark);
            if (c < 0)
                return set_err(p, AFV_E_PARSE);
            TAKE(p);
            if (c == 'u') {
                if (hex4(p, mark, &u) < 0)
                    return AFV_JP_ERROR;
                if (u >= 0xD800 && u < 0xDC00) {
                    if (pending_high)
                        str_utf8(p, 0xFFFD);
                    pending_high = u;
                    continue;
                }
                if (u >= 0xDC00 && u < 0xE000) {
                    if (pending_high) {
                        str_utf8(p, 0x10000 + ((pending_high - 0xD800) << 10) + (u - 0xDC00));
                        pending_high = 0;
                    } else {
                        str_utf8(p, 0xFFFD); /* a lone low surrogate */
                    }
                    continue;
                }
                if (pending_high) {
                    str_utf8(p, 0xFFFD);
                    pending_high = 0;
                }
                str_utf8(p, u);
                continue;
            }
            if (pending_high) {
                str_utf8(p, 0xFFFD);
                pending_high = 0;
            }
            switch (c) {
            case '"': case '\\': case '/': str_putc(p, (unsigned char)c); break;
            case 'b': str_putc(p, '\b'); break;
            case 'f': str_putc(p, '\f'); break;
            case 'n': str_putc(p, '\n'); break;
            case 'r': str_putc(p, '\r'); break;
            case 't': str_putc(p, '\t'); break;
            default: return set_err(p, AFV_E_PARSE);
            }
        }
    }
}

/* -?(0|[1-9][0-9]*)(\.[0-9]+)?([eE][+-]?[0-9]+)? into str (at most str_cap - 1 bytes). */
static int number(AfvJp *p, size_t *mark)
{
    int c, part = 0, digits = 0, lead_zero = 0;
    p->str_len = 0;
    p->trunc = 0;
    c = peek(p, mark);
    if (c == '-') {
        str_putc(p, '-');
        TAKE(p);
    }
    for (;;) {
        c = peek(p, mark);
        if (c >= '0' && c <= '9') {
            if (part == 0 && lead_zero)
                return set_err(p, AFV_E_PARSE); /* 01 */
            if (part == 0 && !digits && c == '0')
                lead_zero = 1;
            digits++;
        } else if (c == '.' && part == 0 && digits) {
            part = 1;
            digits = 0;
        } else if ((c == 'e' || c == 'E') && part < 2 && digits) {
            part = 2;
            digits = 0;
            str_putc(p, (unsigned char)c);
            TAKE(p);
            c = peek(p, mark);
            if (c == '+' || c == '-') {
                str_putc(p, (unsigned char)c);
                TAKE(p);
            }
            continue;
        } else {
            break;
        }
        str_putc(p, (unsigned char)c);
        TAKE(p);
    }
    if (!digits || p->trunc)
        return set_err(p, p->trunc ? AFV_E_TOO_LARGE : AFV_E_PARSE);
    p->str[p->str_len] = '\0';
    return 0;
}

static int literal(AfvJp *p, size_t *mark, const char *word)
{
    for (const char *w = word; *w; w++) {
        if (peek(p, mark) != (unsigned char)*w)
            return set_err(p, AFV_E_PARSE);
        TAKE(p);
    }
    return 0;
}

/* After a scalar or a closed container: what follows it. */
static void after_value(AfvJp *p)
{
    p->state = p->depth ? ST_AFTER : ST_DONE;
}

static AfvJpTok value(AfvJp *p, size_t *mark, int c)
{
    switch (c) {
    case '{':
    case '[':
        if (p->depth >= AFV_JP_DEPTH)
            return (AfvJpTok)set_err(p, AFV_E_TOO_LARGE);
        TAKE(p);
        p->stack[p->depth++] = (uint8_t)c;
        p->state = c == '{' ? ST_KEY_OR_END : ST_VALUE_OR_END;
        return c == '{' ? AFV_JP_OBJ : AFV_JP_ARR;
    case '"':
        if (string(p, mark) < 0)
            return AFV_JP_ERROR;
        after_value(p);
        return AFV_JP_STR;
    case 't':
        if (literal(p, mark, "true") < 0)
            return AFV_JP_ERROR;
        after_value(p);
        return AFV_JP_TRUE;
    case 'f':
        if (literal(p, mark, "false") < 0)
            return AFV_JP_ERROR;
        after_value(p);
        return AFV_JP_FALSE;
    case 'n':
        if (literal(p, mark, "null") < 0)
            return AFV_JP_ERROR;
        after_value(p);
        return AFV_JP_NULL;
    default:
        if (c == '-' || (c >= '0' && c <= '9')) {
            if (number(p, mark) < 0)
                return AFV_JP_ERROR;
            after_value(p);
            return AFV_JP_NUM;
        }
        return (AfvJpTok)set_err(p, AFV_E_PARSE);
    }
}

static AfvJpTok next_token(AfvJp *p, size_t *mark)
{
    for (;;) {
        int c = skip_ws(p, mark);
        if (c == PEEK_ERR)
            return AFV_JP_ERROR;
        p->tok_start = p->offset;
        switch (p->state) {
        case ST_DONE:
            if (c == PEEK_EOF)
                return AFV_JP_EOF;
            return (AfvJpTok)set_err(p, AFV_E_PARSE); /* something after the document */
        case ST_AFTER: {
            int top = p->stack[p->depth - 1];
            if (c == ',') {
                TAKE(p);
                p->state = top == '{' ? ST_KEY : ST_VALUE;
                continue;
            }
            if ((top == '{' && c == '}') || (top == '[' && c == ']')) {
                TAKE(p);
                p->depth--;
                after_value(p);
                return top == '{' ? AFV_JP_OBJ_END : AFV_JP_ARR_END;
            }
            return (AfvJpTok)set_err(p, AFV_E_PARSE);
        }
        case ST_KEY_OR_END:
        case ST_KEY:
            if (c == '}' && p->state == ST_KEY_OR_END) {
                TAKE(p);
                p->depth--;
                after_value(p);
                return AFV_JP_OBJ_END;
            }
            if (c != '"' || string(p, mark) < 0)
                return (AfvJpTok)set_err(p, AFV_E_PARSE);
            c = skip_ws(p, mark);
            if (c != ':')
                return (AfvJpTok)set_err(p, AFV_E_PARSE);
            TAKE(p);
            p->state = ST_VALUE;
            return AFV_JP_KEY;
        case ST_VALUE_OR_END:
            if (c == ']') {
                TAKE(p);
                p->depth--;
                after_value(p);
                return AFV_JP_ARR_END;
            }
            /* fall through */
        default:
            if (c == PEEK_EOF)
                return (AfvJpTok)set_err(p, AFV_E_PARSE);
            return value(p, mark, c);
        }
    }
}

AfvJpTok afv_jp_next(AfvJp *p)
{
    AfvJpTok t;
    size_t mark = p->pos;
    if (p->err)
        return AFV_JP_ERROR;
    t = next_token(p, &mark);
    if (t != AFV_JP_KEY)
        p->tok_end = p->offset;
    if (flush_copy(p, mark, p->pos) < 0)
        return AFV_JP_ERROR;
    return p->err ? AFV_JP_ERROR : t;
}

int afv_jp_finish_value(AfvJp *p, AfvJpTok first)
{
    int depth;
    if (first == AFV_JP_ERROR)
        return p->err ? p->err : AFV_E_PARSE;
    if (first != AFV_JP_OBJ && first != AFV_JP_ARR)
        return first == AFV_JP_KEY || first == AFV_JP_OBJ_END || first == AFV_JP_ARR_END || first == AFV_JP_EOF
                   ? (set_err(p, AFV_E_PARSE), p->err)
                   : 0;
    depth = p->depth - 1; /* the container's own level */
    while (p->depth > depth) {
        AfvJpTok t = afv_jp_next(p);
        if (t == AFV_JP_ERROR || t == AFV_JP_EOF)
            return p->err ? p->err : (set_err(p, AFV_E_PARSE), p->err);
    }
    return 0;
}

int afv_jp_skip(AfvJp *p)
{
    return afv_jp_finish_value(p, afv_jp_next(p));
}

int afv_jp_array_next(AfvJp *p)
{
    size_t mark = p->pos;
    int c;
    if (p->err)
        return p->err;
    if (!p->depth || p->stack[p->depth - 1] != '[' || (p->state != ST_VALUE_OR_END && p->state != ST_AFTER))
        return set_err(p, AFV_E_PARSE), p->err;
    c = skip_ws(p, &mark);
    if (c == ']') {
        TAKE(p);
        p->depth--;
        after_value(p);
        return 0;
    }
    if (p->state == ST_AFTER) {
        if (c != ',')
            return set_err(p, AFV_E_PARSE), p->err;
        TAKE(p);
    } else if (c < 0) {
        return set_err(p, AFV_E_PARSE), p->err;
    }
    p->state = ST_VALUE;
    return 1;
}

int afv_jp_copy(AfvJp *p, AfvSink *sink)
{
    size_t mark = p->pos;
    int c, rc;
    if (p->err)
        return p->err;
    if (p->copy) /* one copy at a time */
        return set_err(p, AFV_E_PARSE), p->err;
    /* the whitespace before the value is not part of it */
    c = skip_ws(p, &mark);
    if (c < 0)
        return p->err ? p->err : (set_err(p, AFV_E_PARSE), p->err);
    p->copy = sink;
    rc = afv_jp_skip(p);
    p->copy = NULL;
    return rc;
}

int afv_jp_int(const AfvJp *p, int64_t *out)
{
    const char *s = p->str;
    uint64_t v = 0;
    int neg = 0;
    if (*s == '-') {
        neg = 1;
        s++;
    }
    if (!*s)
        return AFV_E_PARSE;
    for (; *s; s++) {
        if (*s < '0' || *s > '9')
            return AFV_E_PARSE; /* a fraction or an exponent */
        if (v > (UINT64_C(9223372036854775808) - (uint64_t)(*s - '0')) / 10u)
            return AFV_E_PARSE;
        v = v * 10u + (uint64_t)(*s - '0');
    }
    if (!neg && v > UINT64_C(9223372036854775807))
        return AFV_E_PARSE;
    *out = neg ? (int64_t)(0u - v) : (int64_t)v;
    return 0;
}

int afv_jp_str_is(const AfvJp *p, const char *s)
{
    return !p->trunc && !strcmp(p->str, s);
}
