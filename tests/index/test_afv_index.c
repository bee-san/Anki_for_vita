/* The duplicate index (src/index/afv_index.h): the app's builder (afv_index.c) and a client's lookup
 * (afv_index_lookup.c) on files in memory and, for the publication, in a temporary directory. Built
 * and run with AddressSanitizer and UndefinedBehaviorSanitizer by ci/run.sh's `index` job (AGENTS.md:
 * host tests run under ASan and UBSan). tools/afv_index.py's file is compared with this builder's in
 * tests/index/test_afv_index.py. Lines starting "measure:" are figures docs/duplicate-index.md quotes.
 *
 * A small harness of its own (no third-party test framework): each test a function, CHECK records a
 * failure and goes on, the exit status is the number of failed tests. */
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "afv_index.h"
#include "afv_sha256.h"

/* ---------------- the harness ---------------- */

static int failures, checks;
static const char *current;

#define CHECK(cond, ...) check_((cond) != 0, __FILE__, __LINE__, #cond, "" __VA_ARGS__)
static int check_(int ok, const char *file, int line, const char *what, const char *fmt, ...)
{
    checks++;
    if (!ok) {
        va_list ap;
        failures++;
        fprintf(stderr, "  %s:%d: %s: %s", file, line, current, what);
        if (*fmt) {
            fprintf(stderr, ": ");
            va_start(ap, fmt);
            vfprintf(stderr, fmt, ap);
            va_end(ap);
        }
        fputc('\n', stderr);
    }
    return ok;
}
/* a check whose failure ends the test (a NULL that would be used next) */
#define REQUIRE(cond, ...) do { if (!CHECK(cond, __VA_ARGS__)) return; } while (0)

static void *xmalloc(size_t n)
{
    void *p = malloc(n ? n : 1);
    if (!p) {
        fprintf(stderr, "out of memory\n");
        exit(2);
    }
    return p;
}

/* ---------------- a file in memory, its reads counted ---------------- */

static int reads;
static size_t read_bytes, max_read;

typedef struct {
    const uint8_t *data;
    size_t size;
} Mem;

static int mem_read(void *ctx, uint64_t off, void *dst, size_t n)
{
    const Mem *m = ctx;
    reads++;
    read_bytes += n;
    if (n > max_read)
        max_read = n;
    if (off > m->size || n > m->size - (size_t)off)
        return -1;
    if (n)
        memcpy(dst, m->data + off, n);
    return 0;
}

static Mem file_mem;
static AfvIndexFile file_of(const uint8_t *data, size_t size)
{
    file_mem = (Mem){data, size};
    reads = 0;
    read_bytes = max_read = 0;
    return (AfvIndexFile){&file_mem, size, mem_read};
}

/* ---------------- the builder's output in memory ---------------- */

typedef struct {
    uint8_t *data;
    size_t size, cap;
    int writes, fail_at; /* fail the fail_at-th write (1-based; 0 never) */
} Sink;

static int sink_write(void *ud, uint64_t off, const void *p, size_t n)
{
    Sink *s = ud;
    if (s->fail_at && ++s->writes == s->fail_at)
        return -1;
    if (off + n > s->cap) {
        size_t cap = s->cap ? s->cap : 4096;
        while (cap < off + n)
            cap *= 2;
        s->data = realloc(s->data, cap);
        if (!s->data)
            exit(2);
        memset(s->data + s->cap, 0xEE, cap - s->cap); /* never written: shows up if read */
        s->cap = cap;
    }
    memcpy(s->data + off, p, n);
    if (off + n > s->size)
        s->size = (size_t)(off + n);
    return 0;
}

/* ---------------- notes ---------------- */

static const char *const lapis[] = {"Expression", "ExpressionFurigana", "ExpressionReading", "ExpressionAudio",
                                    "SelectionText", "MainDefinition", "DefinitionPicture", "Sentence",
                                    "SentenceFurigana", "SentenceAudio", "Picture", "Glossary", "Hint",
                                    "IsWordAndSentenceCard", "IsClickCard", "IsSentenceCard", "IsAudioCard",
                                    "PitchPosition", "PitchCategories", "Frequency", "FreqSort", "MiscInfo"};
static const char *const basic[] = {"Front", "Back"};
static const char *const vocab[] = {"expression", "Meaning"}; /* the field matched ignoring ASCII case */
enum { LAPIS = 1, BASIC = 2, VOCAB = 3, OTHER = 4 };

typedef struct {
    int64_t type;
    const char *const *names;
    int n_names;
    char *flds;
    size_t len;
} Note;

static const char *type_name(int64_t t)
{
    return t == LAPIS ? "Lapis" : t == BASIC ? "Basic" : t == VOCAB ? "Vocab" : "Kiku";
}

typedef struct {
    Note *notes;
    size_t n, i;
    int fail_at; /* next() fails at this note (1-based) */
    int rewinds, shrink_on_rewind;
} Source;

/* A note type's field names joined by 0x1F, as afv_index_notetype takes them (one buffer per array). */
static const char *joined(const char *const *names, int n)
{
    static struct {
        const char *const *names;
        char text[1024];
    } cache[8];
    for (int i = 0; i < 8; i++) {
        size_t len = 0;
        if (cache[i].names == names)
            return cache[i].text;
        if (cache[i].names)
            continue;
        cache[i].names = names;
        for (int k = 0; k < n; k++) {
            size_t m = strlen(names[k]);
            if (k)
                cache[i].text[len++] = 0x1F;
            memcpy(cache[i].text + len, names[k], m);
            len += m;
        }
        cache[i].text[len] = '\0';
        return cache[i].text;
    }
    return "";
}

static int src_next(void *ud, AfvIndexNote *out)
{
    Source *s = ud;
    const Note *n;
    if (s->fail_at && (int)s->i + 1 == s->fail_at)
        return -1;
    if (s->i >= s->n)
        return 0;
    n = &s->notes[s->i++];
    *out = (AfvIndexNote){n->type, type_name(n->type), joined(n->names, n->n_names), n->flds, n->len};
    return 1;
}

static int src_rewind(void *ud)
{
    Source *s = ud;
    s->i = 0;
    s->rewinds++;
    if (s->shrink_on_rewind && s->n > 1)
        s->n--; /* the collection changed between two passes */
    return 0;
}

/* Fields joined by 0x1F, as notes.flds */
static char *join(const char *const *fields, int n, size_t *len)
{
    size_t total = 0;
    char *out, *p;
    for (int i = 0; i < n; i++)
        total += strlen(fields[i] ? fields[i] : "") + 1;
    p = out = xmalloc(total + 1);
    for (int i = 0; i < n; i++) {
        size_t k = strlen(fields[i] ? fields[i] : "");
        memcpy(p, fields[i] ? fields[i] : "", k);
        p += k;
        if (i + 1 < n)
            *p++ = 0x1F;
    }
    *p = '\0';
    *len = (size_t)(p - out);
    return out;
}

static Note lapis_note(const char *expression, const char *reading)
{
    const char *f[22] = {0};
    Note n = {LAPIS, lapis, 22, NULL, 0};
    f[0] = expression;
    f[2] = reading;
    f[5] = "<div class=\"yomitan-glossary\"><ol><li>a meaning</li></ol></div>";
    f[7] = "猫が<b>好き</b>";
    f[21] = "a game (2026-10-19 09:00)";
    n.flds = join(f, 22, &n.len);
    return n;
}

static Note two_field_note(int64_t type, const char *const *names, const char *a, const char *b)
{
    const char *f[2] = {a, b};
    Note n = {type, names, 2, NULL, 0};
    n.flds = join(f, 2, &n.len);
    return n;
}

static void free_notes(Note *notes, size_t n)
{
    for (size_t i = 0; i < n; i++)
        free(notes[i].flds);
    free(notes);
}

/* ---------------- words ---------------- */

static uint64_t rng = 88172645463325252ull;
static uint64_t next_rand(void)
{
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return rng;
}

static const char *const kanji[] = {"猫", "犬", "日", "本", "語", "学", "生", "先", "年", "食", "飲", "見", "行",
                                    "来", "話", "書", "読", "手", "目", "耳", "山", "川", "空", "海", "雨", "雪",
                                    "春", "夏", "秋", "冬", "朝", "夜", "時", "間", "人", "子", "女", "男"};
static const char *const hira[] = {"あ", "い", "う", "え", "お", "か", "き", "く", "け", "こ", "さ", "し", "す",
                                   "せ", "そ", "た", "ち", "つ", "て", "と", "な", "に", "ぬ", "ね", "の", "は",
                                   "ひ", "ふ", "へ", "ほ", "ま", "み", "む", "め", "も", "や", "ゆ", "よ", "ら",
                                   "り", "る", "れ", "ろ", "わ", "を", "ん", "が", "ぎ", "ぐ", "っ", "ゃ", "ー"};

/* The i-th word: its form, kanji (i's digits in base 38, so every form is another) and, for every
 * third, okurigana; its reading in hiragana (both plain). tests/index/test_afv_index.py's word(). */
static void make_word(unsigned i, char *form, char *reading, size_t cap)
{
    unsigned v = i;
    form[0] = reading[0] = '\0';
    do {
        strncat(form, kanji[v % 38], cap - strlen(form) - 1);
        strncat(reading, hira[(v + i) % 52], cap - strlen(reading) - 1);
        strncat(reading, hira[(v / 7 + i) % 46], cap - strlen(reading) - 1);
    } while (v /= 38);
    if (i % 3 == 0) {
        strncat(form, hira[i % 46], cap - strlen(form) - 1);
        strncat(reading, hira[i % 46], cap - strlen(reading) - 1);
    }
}

static void to_katakana(const char *h, char *out, size_t cap)
{
    size_t n = 0;
    const uint8_t *p = (const uint8_t *)h;
    while (*p && n + 4 < cap) {
        if (p[0] == 0xE3 && (p[1] == 0x81 || p[1] == 0x82) && (p[2] & 0xC0) == 0x80) {
            uint32_t cp = (uint32_t)(p[0] & 0x0F) << 12 | (uint32_t)(p[1] & 0x3F) << 6 | (p[2] & 0x3Fu);
            if (cp >= 0x3041 && cp <= 0x3096)
                cp += 0x60;
            out[n++] = (char)(0xE0 | cp >> 12);
            out[n++] = (char)(0x80 | (cp >> 6 & 0x3F));
            out[n++] = (char)(0x80 | (cp & 0x3F));
            p += 3;
        } else {
            out[n++] = (char)*p++;
        }
    }
    out[n] = '\0';
}

/* A note of word i as a collection has one: a Lapis note, a Basic one, one without a reading, with
 * HTML, furigana or katakana around the same plain form and reading. Returns what the request
 * {"key": "Expression", "reading": "ExpressionReading", every note type} finds. */
enum { AS_PAIR, AS_FORM, AS_NONE };
static int word_note(unsigned i, Note *out, char *form, char *reading)
{
    char f[256], r[256], kata[256];
    make_word(i, form, reading, 96);
    switch (i % 8) {
    case 0: *out = lapis_note(form, reading); return AS_PAIR;
    case 1: snprintf(f, sizeof(f), "<b>%s</b>&nbsp;", form); *out = lapis_note(f, reading); return AS_PAIR;
    case 2: to_katakana(reading, kata, sizeof(kata)); *out = lapis_note(form, kata); return AS_PAIR;
    case 3: snprintf(f, sizeof(f), " %s[%s] ", form, reading); snprintf(r, sizeof(r), "<span>%s</span>", reading);
            *out = lapis_note(f, r); return AS_PAIR;
    case 4: *out = lapis_note(form, ""); return AS_FORM; /* no reading: the form alone matches */
    case 5: *out = two_field_note(VOCAB, vocab, form, "a meaning"); return AS_FORM;
    case 6: *out = two_field_note(BASIC, basic, form, reading); return AS_NONE; /* no Expression field */
    default: snprintf(f, sizeof(f), "%s", form); snprintf(r, sizeof(r), "%s[sound:x.mp3]", reading);
             *out = lapis_note(f, r); return AS_PAIR;
    }
}

/* ---------------- requests and building ---------------- */

static AfvIndexRequest request_of(const char *key, const char *reading, const char *const *types, int n)
{
    AfvIndexRequest r;
    memset(&r, 0, sizeof(r));
    snprintf(r.key, sizeof(r.key), "%s", key);
    snprintf(r.reading, sizeof(r.reading), "%s", reading ? reading : "");
    for (int i = 0; i < n; i++)
        snprintf(r.notetypes[i], sizeof(r.notetypes[i]), "%s", types[i]);
    r.n_notetypes = n;
    return r;
}

static AfvIndexRequest lapis_request;

static AfvIndexParams params(void)
{
    AfvIndexParams p = {&lapis_request, 1791158400123ull, 1791158460456ull, 0};
    return p;
}

/* The index of notes in mem_size bytes (0: what holds every key). */
static int build(Note *notes, size_t n, size_t mem_size, int rewind, const AfvIndexParams *p, Sink *out,
                 AfvIndexStats *st)
{
    Source src = {notes, n, 0, 0, 0, 0};
    AfvIndexSource s = {&src, src_next, rewind ? src_rewind : NULL};
    AfvIndexSink k = {out, sink_write};
    void *mem;
    int rc;
    if (!mem_size)
        mem_size = afv_index_mem_for((uint32_t)n);
    mem = xmalloc(mem_size);
    memset(mem, 0x5A, mem_size);
    memset(out, 0, sizeof(*out));
    rc = afv_index_build(mem, mem_size, p, &s, &k, st);
    CHECK(st->mem_peak <= mem_size, "%zu of %zu", st->mem_peak, mem_size);
    free(mem);
    return rc;
}

static uint64_t ref_key(const char *form, size_t fl, const char *reading, size_t rl, int pair)
{
    AfvSha256 c;
    uint8_t d[32], kind = pair ? 2 : 1;
    uint64_t v = 0;
    afv_sha256_init(&c);
    afv_sha256_update(&c, &kind, 1);
    afv_sha256_update(&c, form, fl);
    if (pair) {
        afv_sha256_update(&c, "\x1f", 1);
        afv_sha256_update(&c, reading, rl);
    }
    afv_sha256_final(&c, d);
    for (int i = 0; i < 8; i++)
        v = v << 8 | d[i];
    return v;
}

static int check_file(const Sink *s, AfvIndexInfo *info)
{
    static uint8_t scratch[8192];
    AfvIndexFile f = file_of(s->data, s->size);
    return afv_index_check(&f, scratch, sizeof(scratch), info);
}

static int find(const Sink *s, uint64_t request_hash, const char *form, const char *reading)
{
    AfvIndexFile f = file_of(s->data, s->size);
    AfvIndexKeys k;
    int rc = afv_index_keys(form, reading, &k);
    return rc ? rc : afv_index_lookup(&f, request_hash, &k);
}

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint64_t get64(const uint8_t *p)
{
    return get32(p) | (uint64_t)get32(p + 4) << 32;
}

/* ---------------- SHA-256 ---------------- */

static void hex(const uint8_t *d, size_t n, char *out)
{
    for (size_t i = 0; i < n; i++)
        sprintf(out + 2 * i, "%02x", d[i]);
}

static void test_sha256_vectors(void)
{
    static const struct {
        const char *in, *out;
    } v[] = {
        {"", "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"},
        {"abc", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"},
        {"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
         "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"},
        {"abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmnoijklmnopjklmnopqklmnopqrlmnopqrsmnopqrst"
         "nopqrstu",
         "cf5b16a778af8380036ce59e7b0492370b249b11e8f07a51afac45037afee9d1"},
    };
    for (size_t i = 0; i < sizeof(v) / sizeof(v[0]); i++) {
        AfvSha256 c;
        uint8_t d[32];
        char h[65];
        size_t n = strlen(v[i].in);
        /* whole, then a byte at a time */
        afv_sha256_init(&c);
        afv_sha256_update(&c, v[i].in, n);
        afv_sha256_final(&c, d);
        hex(d, 32, h);
        CHECK(!strcmp(h, v[i].out), "%s", v[i].in);
        afv_sha256_init(&c);
        for (size_t k = 0; k < n; k++)
            afv_sha256_update(&c, v[i].in + k, 1);
        afv_sha256_final(&c, d);
        hex(d, 32, h);
        CHECK(!strcmp(h, v[i].out), "%s, a byte at a time", v[i].in);
    }
    { /* a million 'a's, in pieces of 1,000 */
        AfvSha256 c;
        uint8_t d[32];
        char block[1000], h[65];
        memset(block, 'a', sizeof(block));
        afv_sha256_init(&c);
        for (int i = 0; i < 1000; i++)
            afv_sha256_update(&c, block, sizeof(block));
        afv_sha256_final(&c, d);
        hex(d, 32, h);
        CHECK(!strcmp(h, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"));
    }
}

/* ---------------- the request ---------------- */

static int parse(const char *json, AfvIndexRequest *r)
{
    return afv_index_request_parse(json, strlen(json), r);
}

static void test_requests(void)
{
    static const char *const valid[] = {
        "{\"v\": 1, \"notetypes\": [\"Lapis\"], \"key\": \"Expression\", \"reading\": \"ExpressionReading\"}",
        " \r\n\t{\"key\":\"Expression\",\"v\":1}\n",
        "{\"v\": 1, \"key\": \"Expression\", \"reading\": null}",
        "{\"v\": 1, \"key\": \"Expression\", \"reading\": \"\"}",
        "{\"v\": 1, \"key\": \"Expression\", \"notetypes\": []}",
        "{\"v\": 1, \"key\": \"Expression\", \"x\": {\"a\": [1, 2.5e-3, true, false, null, \"\\ud83d\\ude00\"]}}",
        "{\"v\": 1, \"key\": \"\\u0045xpression\"}",
        "{\"v\": 1, \"key\": \"\\ud83d\\ude00\", \"notetypes\": [\"日本語\", \"Kiku\"]}",
        "{\"v\": 1, \"key\": \"x\", \"a\": {\"key\": 1}, \"b\": [{\"key\": 2}, {\"key\": 3}]}", /* other objects' */
        "{\"v\": 1, \"key\": \"x\", \"Key\": \"y\", \"k\\u00e9y\": 1, \"k\xC3\xA8y\": 2}",          /* other keys */
    };
    static const char *const invalid[] = {
        "", "[]", "{}", "1", "{\"v\": 1}", "{\"key\": \"x\"}", "{\"v\": 2, \"key\": \"x\"}",
        "{\"v\": 1.0, \"key\": \"x\"}", "{\"v\": 1e0, \"key\": \"x\"}", "{\"v\": true, \"key\": \"x\"}",
        "{\"v\": \"1\", \"key\": \"x\"}", "{\"v\": 01, \"key\": \"x\"}", "{\"v\": 1, \"key\": \"\"}",
        "{\"v\": 1, \"key\": null}", "{\"v\": 1, \"key\": [\"x\"]}", "{\"v\": 1, \"key\": \"a\\u0000b\"}",
        "{\"v\": 1, \"key\": \"a\\tb\"}", "{\"v\": 1, \"key\": \"a\x7f\"}", "{\"v\": 1, \"key\": \"\\ud800\"}",
        "{\"v\": 1, \"key\": \"x\", \"reading\": 3}", "{\"v\": 1, \"key\": \"x\", \"reading\": true}",
        "{\"v\": 1, \"key\": \"x\", \"notetypes\": null}", "{\"v\": 1, \"key\": \"x\", \"notetypes\": \"Lapis\"}",
        "{\"v\": 1, \"key\": \"x\", \"notetypes\": [\"\"]}", "{\"v\": 1, \"key\": \"x\", \"notetypes\": [1]}",
        "{\"v\": 1, \"key\": \"x\",}", "{\"v\": 1 \"key\": \"x\"}", "{\"v\": 1, \"key\": \"x\"} x",
        "{\"v\": 1, \"key\": \"x\", \"y\": NaN}", "{\"v\": 1, \"key\": \"x\", \"y\": -Infinity}",
        "\xEF\xBB\xBF{\"v\": 1, \"key\": \"x\"}", "{\"v\": 1, \"key\": \"\xC3\x28\"}", "{\"v\": 1, \"key\": \"\xED\xA0\x80\"}",
        "{\"v\": 1, \"key\": \"x\", \"y\": \"a\nb\"}", "{\"v\": 1, \"key\": \"x\", \"y\": \"\\x\"}",
        "{\"v\": 1, \"key\": \"x\", \"y\": [1, 2}", "{'v': 1, 'key': 'x'}",
        /* the interface's rules for any of its JSON files: no key twice in any object (as decoded text),
         * no NUL and no lone surrogate in any string */
        "{\"v\": 1, \"key\": 5, \"key\": \"Expression\"}", "{\"v\": 1, \"key\": \"x\", \"\\u006bey\": \"x\"}",
        "{\"v\": 1, \"key\": \"x\", \"a\": {\"y\": 1, \"z\": [{}], \"y\": 2}}",
        "{\"v\": 1, \"key\": \"x\", \"a\": [{\"\\u00e9\": 1, \"\xC3\xA9\": 2}]}",
        "{\"v\": 1, \"key\": \"x\", \"a\": {\"\\ud83d\\ude00\": 1, \"\xF0\x9F\x98\x80\": 2}}",
        "{\"k\\u0000ey\": 3, \"v\": 1, \"key\": \"x\"}", "{\"v\": 1, \"key\": \"x\", \"a\": \"\\u0000\"}",
        "{\"v\": 1, \"key\": \"x\", \"a\": [[\"\\ud800\"]]}", "{\"v\": 1, \"key\": \"x\", \"a\": {\"b\": \"\\udc00\"}}",
        "{\"v\": 1, \"key\": \"x\", \"a\": \"\\ud83d\\u0041\"}", "{\"\\udfff\": 1, \"v\": 1, \"key\": \"x\"}",
    };
    AfvIndexRequest a, b;
    for (size_t i = 0; i < sizeof(valid) / sizeof(valid[0]); i++)
        CHECK(parse(valid[i], &a) == 0, "%s", valid[i]);
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++)
        CHECK(parse(invalid[i], &a) < 0, "%s", invalid[i]);
    REQUIRE(parse(valid[0], &a) == 0);
    CHECK(!strcmp(a.key, "Expression") && !strcmp(a.reading, "ExpressionReading") && a.n_notetypes == 1 &&
          !strcmp(a.notetypes[0], "Lapis"));
    REQUIRE(parse(valid[7], &a) == 0);
    CHECK(!strcmp(a.key, "\xF0\x9F\x98\x80") && a.n_notetypes == 2 && !strcmp(a.notetypes[0], "日本語"));
    /* the limits: 16 note types, 128-byte names, 64 nested containers, 64 KiB */
    {
        char json[4096], name[200];
        int n = snprintf(json, sizeof(json), "{\"v\": 1, \"key\": \"x\", \"notetypes\": [");
        for (int i = 0; i < 17; i++)
            n += snprintf(json + n, sizeof(json) - (size_t)n, "%s\"t%d\"", i ? ", " : "", i);
        snprintf(json + n, sizeof(json) - (size_t)n, "]}");
        CHECK(parse(json, &a) < 0, "17 note types");
        n = snprintf(json, sizeof(json), "{\"v\": 1, \"key\": \"x\", \"notetypes\": [");
        for (int i = 0; i < 16; i++)
            n += snprintf(json + n, sizeof(json) - (size_t)n, "%s\"t%d\"", i ? ", " : "", i);
        snprintf(json + n, sizeof(json) - (size_t)n, "]}");
        CHECK(parse(json, &a) == 0 && a.n_notetypes == 16, "16 note types");
        memset(name, 'k', 129);
        name[129] = '\0';
        snprintf(json, sizeof(json), "{\"v\": 1, \"key\": \"%s\"}", name);
        CHECK(parse(json, &a) < 0, "a 129-byte name");
        name[128] = '\0';
        snprintf(json, sizeof(json), "{\"v\": 1, \"key\": \"%s\"}", name);
        CHECK(parse(json, &a) == 0 && strlen(a.key) == 128, "a 128-byte name");
        for (int depth = 63; depth <= 64; depth++) { /* containers inside the request: 63 more are 64 levels */
            n = snprintf(json, sizeof(json), "{\"v\": 1, \"key\": \"x\", \"y\": ");
            for (int i = 0; i < depth; i++)
                json[n++] = '[';
            for (int i = 0; i < depth; i++)
                json[n++] = ']';
            snprintf(json + n, sizeof(json) - (size_t)n, "}");
            CHECK((parse(json, &a) == 0) == (depth == 63), "%d nested arrays", depth);
        }
        {
            size_t big = AFV_INDEX_REQUEST_MAX + 1;
            char *s = xmalloc(big);
            memset(s, ' ', big);
            memcpy(s, "{\"v\": 1, \"key\": \"x\"}", 20);
            CHECK(afv_index_request_parse(s, big, &a) < 0, "over 64 KiB");
            CHECK(afv_index_request_parse(s, big - 1, &a) == 0, "64 KiB");
            free(s);
        }
    }
    /* the parser keeps each open object's own keys apart (it has no recursion: an explicit stack):
     * a key again in an outer object after an inner one closed, a key of an inner object equal to an
     * outer one's (allowed), and deep mixed nesting */
    {
        static const char *const nested_ok[] = {
            "{\"v\": 1, \"key\": \"x\", \"a\": {\"x\": {\"y\": 1, \"z\": 2}, \"w\": [1, {\"y\": 1}], \"y\": 3}}",
            "{\"v\": 1, \"key\": \"x\", \"a\": [{\"k\": [{\"k\": [{\"k\": []}]}]}], \"b\": {\"k\": {}}}",
            "{\"v\": 1, \"key\": \"x\", \"a\": [[], {}, [{}], {\"q\": []}, \"s\", 1, true, null]}",
        };
        static const char *const nested_bad[] = {
            "{\"v\": 1, \"key\": \"x\", \"a\": {\"x\": {\"y\": 1}, \"x\": 2}}",
            "{\"v\": 1, \"key\": \"x\", \"a\": [{\"p\": [1, {\"q\": 1, \"r\": [2], \"q\": 3}]}]}",
            "{\"v\": 1, \"key\": \"x\", \"a\": {\"b\": [{}]}, \"key\": \"y\"}",
            "{\"v\": 1, \"key\": \"x\", \"a\": [{\"b\": 1}, {\"b\": 2, \"c\": 3, \"b\": 4}]}",
            "{\"v\": 1, \"key\": \"x\", \"a\": {\"b\": 1,}}",
            "{\"v\": 1, \"key\": \"x\", \"a\": [1, 2,]}",
            "{\"v\": 1, \"key\": \"x\", \"a\": {\"b\" 1}}",
            "{\"v\": 1, \"key\": \"x\", \"a\": [{\"b\": 1]}",
        };
        char deep[2048];
        int n;
        for (size_t i = 0; i < sizeof(nested_ok) / sizeof(nested_ok[0]); i++)
            CHECK(parse(nested_ok[i], &a) == 0, "%s", nested_ok[i]);
        for (size_t i = 0; i < sizeof(nested_bad) / sizeof(nested_bad[0]); i++)
            CHECK(parse(nested_bad[i], &a) < 0, "%s", nested_bad[i]);
        /* 62 containers inside the request, alternating objects and arrays, around an object (the 63rd,
         * the deepest a request may have) with a key given twice, then with it once */
        for (int twice = 1; twice >= 0; twice--) {
            n = snprintf(deep, sizeof(deep), "{\"v\": 1, \"key\": \"x\", \"y\": ");
            for (int i = 0; i < 62; i++)
                n += snprintf(deep + n, sizeof(deep) - (size_t)n, i % 2 ? "[" : "{\"k\": ");
            n += snprintf(deep + n, sizeof(deep) - (size_t)n, twice ? "{\"m\": 1, \"m\": 2}" : "{\"m\": 1}");
            for (int i = 61; i >= 0; i--)
                n += snprintf(deep + n, sizeof(deep) - (size_t)n, i % 2 ? "]" : "}");
            snprintf(deep + n, sizeof(deep) - (size_t)n, "}");
            CHECK((parse(deep, &a) == 0) == !twice, "%s", twice ? "a key twice 63 levels down" : "63 levels, alternating");
        }
    }
    /* the hash: the order and ASCII case of the note types and the names' ASCII case do not count;
     * a repeated note type neither; anything else does */
    REQUIRE(parse("{\"v\":1,\"notetypes\":[\"Lapis\",\"Kiku\"],\"key\":\"Expression\",\"reading\":\"ExpressionReading\"}", &a) == 0);
    REQUIRE(parse("{\"v\":1,\"notetypes\":[\"kiku\",\"LAPIS\",\"lapis\"],\"key\":\"EXPRESSION\",\"reading\":\"expressionreading\"}", &b) == 0);
    CHECK(afv_index_request_hash(&a) == afv_index_request_hash(&b));
    REQUIRE(parse("{\"v\":1,\"notetypes\":[\"Lapis\"],\"key\":\"Expression\",\"reading\":\"ExpressionReading\"}", &b) == 0);
    CHECK(afv_index_request_hash(&a) != afv_index_request_hash(&b));
    REQUIRE(parse("{\"v\":1,\"notetypes\":[\"Lapis\",\"Kiku\"],\"key\":\"Expression\"}", &b) == 0);
    CHECK(afv_index_request_hash(&a) != afv_index_request_hash(&b));
    REQUIRE(parse("{\"v\":1,\"key\":\"Expression\",\"reading\":\"ExpressionReading\"}", &b) == 0);
    printf("measure: request {Expression, ExpressionReading, every note type} hash %016llx\n",
           (unsigned long long)afv_index_request_hash(&b));
    /* clients */
    CHECK(afv_index_client_ok("rubi") && afv_index_client_ok("a-b_9") && afv_index_client_ok("abcdefghijklmnopqrstuvwxyz012345"));
    CHECK(!afv_index_client_ok("") && !afv_index_client_ok("Rubi") && !afv_index_client_ok("a/b") &&
          !afv_index_client_ok("a.b") && !afv_index_client_ok("abcdefghijklmnopqrstuvwxyz0123456") && !afv_index_client_ok(NULL));
}

/* ---------------- normalisation ---------------- */

static void test_normalisation_cases(void)
{
    static const struct {
        const char *in, *out;
        int reading;
    } cases[] = {
        {"猫", "猫", 0},
        {"<b>猫</b>", "猫", 0},
        {"<div>日本語</div><br>", "日本語", 0},
        {"<span style=\"color: rgb(0, 0, 0);\">勉強</span>", "勉強", 0},
        {"<!-- a comment -->猫", "猫", 0},
        {"<!-- a > b -->猫", "猫", 0},
        {"<style>b { color: red }</style>猫", "猫", 0},  /* Anki strips these elements whole */
        {"<STYLE type=\"x\">a</Style>猫<script>x()</script>", "猫", 0},
        {"<style>猫", "猫", 0},                           /* no </style>: the tag alone */
        {"<styles>猫</styles>", "猫", 0},                 /* only a literal </style> closes one, as Anki's */
        {"a < b", "a < b", 0},
        {"&lt;猫&gt;", "<猫>", 0},
        {"&amp;lt;", "&lt;", 0},                          /* decoded once */
        {"R&amp;B", "R&B", 0},
        {"&quot;猫&apos;", "\"猫'", 0},
        {"&nbsp;猫&nbsp;&nbsp;犬&nbsp;", "猫 犬", 0},
        {"猫&#12288;犬", "猫 犬", 0},
        {"&#x732B;&#29483;&#X732b;", "猫猫猫", 0},
        {"&#0;&#xD800;&#x110000;&#12345678;&#x;&#;&unknown;&amp", "&#0;&#xD800;&#x110000;&#12345678;&#x;&#;&unknown;&amp", 0},
        {"漢字[かんじ]", "漢字", 0},
        {"漢字[かんじ]", "かんじ", 1},
        {"日本[にほん] 語[ご]", "日本語", 0},
        {"日本[にほん] 語[ご]", "にほんご", 1},
        {"これは 日本[にほん]", "これは日本", 0},
        {"食[た]べる", "食べる", 0},
        {"食[た]べる", "たべる", 1},
        {"[かんじ]", "[かんじ]", 0},                        /* no base */
        {"a [x]", "a [x]", 0},
        {"漢字[]", "漢字[]", 0},                            /* no reading */
        {"漢字[かんじ", "漢字[かんじ", 0},
        {"猫[sound:neko.mp3]", "猫", 0},
        {"猫[sound:neko.mp3]", "猫", 1},
        {"[sound:x.mp3]", "", 0},
        {"猫 [sound:x.mp3]", "猫", 0},
        {"ＡＢＣ１２３！～", "ABC123!~", 0},
        {"Ｔシャツ", "Tシャツ", 0},
        {"漢字［かんじ］", "漢字[かんじ]", 0},                /* full-width brackets are folded after the furigana */
        {"  猫\t\n犬  ", "猫 犬", 0},
        {"\xE3\x80\x80猫\xE3\x80\x80", "猫", 0},
        {"\xC2\xA0猫\xC2\xA0", "猫", 0},
        {"コーヒー", "コーヒー", 0},
        {"コーヒー", "こーひー", 1},
        {"ヴァイオリン", "ゔぁいおりん", 1},
        {"ヽヾヷヺ", "ゝゞヷヺ", 1},
        {"", "", 0},
        {"   ", "", 0},
        {"<img src=\"neko.jpg\">", "", 0},                    /* a field holding only a picture */
        {"<img src=\"a.jpg\"><br>&nbsp;", "", 1},
        {"à la carte", "à la carte", 0},                      /* C3 A0: its byte 0xA0 is no space */
        {"ムム", "ムム", 0},                                   /* E3 83 A0 */
        {"ムム", "むむ", 1},
        {"\xF0\xA0\x80\xA0", "\xF0\xA0\x80\xA0", 0},           /* U+20020 */
        {"\xA0x\xA0", "\xA0x\xA0", 0},                         /* bytes 0xA0 alone */
        {"\xE3\x83", "\xE3\x83", 1},                           /* a cut sequence */
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        char buf[256];
        size_t n = strlen(cases[i].in);
        memcpy(buf, cases[i].in, n + 1);
        n = afv_index_normalize(buf, n, cases[i].reading);
        CHECK(n == strlen(cases[i].out) && !memcmp(buf, cases[i].out, n) && buf[n] == '\0', "%s (%s): %s",
              cases[i].in, cases[i].reading ? "reading" : "form", buf);
    }
}

/* A client's keys of a plain word are those of the word written into a field with HTML escaping:
 * afv_index_keys == normalize(escape(x)). */
static void escape(const char *s, char *out, size_t cap)
{
    size_t n = 0;
    for (; *s && n + 7 < cap; s++) {
        const char *e = *s == '&' ? "&amp;" : *s == '<' ? "&lt;" : *s == '>' ? "&gt;" : *s == '"' ? "&quot;" : NULL;
        if (e) {
            memcpy(out + n, e, strlen(e));
            n += strlen(e);
        } else {
            out[n++] = *s;
        }
    }
    out[n] = '\0';
}

static void test_plain_words_are_their_escaped_fields(void)
{
    static const char *const pieces[] = {
        "a", "Z", "0", "!", "~", "&", "<", ">", "\"", "'", ";", "#", "]", " ", "  ", "\t", "\n", "\r",
        "\xC2\xA0", "\xE3\x80\x80", "à", "é", "ム", "ア", "ヴ", "ヽ", "ヷ", "ー", "猫", "語", "か", "ゃ",
        "Ａ", "！", "～", "｟", "＼", "😀", "\xF0\xA0\x80\xA0", "\xA0", "\xE3\x83", "\xC2", "&nbsp;", "&amp;", "&#12288;",
        "<b>", "</b>", "<!--", "-->", "<style>", "</style>"};
    const int n_pieces = (int)(sizeof(pieces) / sizeof(pieces[0]));
    int compared = 0;
    for (int t = 0; t < 20000; t++) {
        char x[128] = "", r[128] = "", ex[1024], er[1024];
        AfvIndexKeys k;
        int len = (int)(next_rand() % 8), rlen = (int)(next_rand() % 6), rc;
        size_t fl, rl;
        for (int i = 0; i < len; i++)
            strncat(x, pieces[next_rand() % (unsigned)n_pieces], sizeof(x) - strlen(x) - 1);
        for (int i = 0; i < rlen; i++)
            strncat(r, pieces[next_rand() % (unsigned)n_pieces], sizeof(r) - strlen(r) - 1);
        rc = afv_index_keys(x, r, &k);
        escape(x, ex, sizeof(ex));
        escape(r, er, sizeof(er));
        fl = afv_index_normalize(ex, strlen(ex), 0);
        rl = afv_index_normalize(er, strlen(er), 1);
        if (!fl) {
            CHECK(rc == AFV_INDEX_NOKEY, "[%s]: no key expected", x);
            continue;
        }
        if (!CHECK(rc == 0, "[%s]: a key expected", x))
            continue;
        CHECK(k.form == ref_key(ex, fl, NULL, 0, 0), "[%s]: form key", x);
        CHECK(k.has_pair == (rl > 0), "[%s|%s]: pair", x, r);
        if (rl)
            CHECK(k.pair == ((k.form & 0xFFFFFFFF00000000ull) | ref_key(ex, fl, er, rl, 1) >> 32), "[%s|%s]", x, r);
        compared++;
    }
    CHECK(compared > 10000);
    {
        AfvIndexKeys k;
        CHECK(afv_index_keys("漢字[かんじ]", "かんじ", &k) == AFV_INDEX_NOKEY);
        CHECK(afv_index_keys("漢字", "かんじ[x]", &k) == 0 && !k.has_pair);
        CHECK(afv_index_keys("", "かんじ", &k) == AFV_INDEX_NOKEY);
        CHECK(afv_index_keys(NULL, NULL, &k) == AFV_INDEX_NOKEY);
        CHECK(afv_index_keys(" \xE3\x80\x80 ", NULL, &k) == AFV_INDEX_NOKEY);
        CHECK(afv_index_keys("漢字", NULL, &k) == 0 && !k.has_pair);
        CHECK(afv_index_keys("漢字", "", &k) == 0 && !k.has_pair);
    }
}

/* Known answers (tools/afv_index.py's and Rubi's reader's too). */
static void test_known_keys(void)
{
    AfvIndexKeys k;
    REQUIRE(afv_index_keys("猫", "ねこ", &k) == 0 && k.has_pair);
    CHECK(k.form == 0xc26efe5d3e6897eeull && k.pair == 0xc26efe5dbf385828ull, "%016llx %016llx",
          (unsigned long long)k.form, (unsigned long long)k.pair);
}

/* ---------------- the file ---------------- */

/* Every word's note is found as it should be, words of no note are not, and the file is as the
 * format says; a note type the request does not name is not indexed. */
static void test_every_key_is_found_and_absent_ones_are_not(void)
{
    enum { N = 30000 };
    Note *notes = calloc(N, sizeof(Note));
    int *kind = calloc(N, sizeof(int));
    char (*forms)[128] = calloc(N, 128), (*readings)[128] = calloc(N, 128);
    AfvIndexParams p = params();
    AfvIndexStats st;
    AfvIndexInfo info;
    AfvIndexRequest only_lapis;
    Sink out;
    uint64_t h = afv_index_request_hash(&lapis_request);
    unsigned wrong = 0, other_reading = 0, false_pos = 0;
    REQUIRE(notes && kind && forms && readings);
    for (unsigned i = 0; i < N; i++)
        kind[i] = word_note(i, &notes[i], forms[i], readings[i]);
    REQUIRE(build(notes, N, 0, 1, &p, &out, &st) == 0);
    CHECK(st.notes == N - N / 8 && st.passes == 1 && st.exact && !st.lost && !st.over_cap && !st.over_bucket);
    CHECK(st.keyed == N - N / 8, "%u", st.keyed); /* the Basic notes' type has no Expression: not of the index */
    CHECK(st.keys == st.keyed);                     /* every word is distinct */
    CHECK(st.bits == 11 && st.largest <= AFV_INDEX_MAX_BUCKET, "%u %u", st.bits, st.largest);
    CHECK(out.size == st.bytes && st.bytes == AFV_INDEX_HEADER + 4u * ((1u << st.bits) + 1) + 8u * st.keys);
    REQUIRE(check_file(&out, &info) == 0);
    CHECK(info.keys == st.keys && info.bits == st.bits && info.flags == AFV_INDEX_F_EXACT && info.request_hash == h);
    CHECK(info.notes == N - N / 8 && info.keyed == st.keyed && info.source_mod_ms == p.source_mod_ms &&
          info.built_ms == p.built_ms);
    CHECK(!strcmp(info.key_name, "Expression") && !strcmp(info.reading_name, "ExpressionReading"));
    for (unsigned i = 0; i < N; i++) {
        int want = kind[i] == AS_PAIR ? AFV_INDEX_PAIR : kind[i] == AS_FORM ? AFV_INDEX_FORM : AFV_INDEX_NONE;
        int rc = find(&out, h, forms[i], readings[i]);
        wrong += rc != want;
        CHECK(rc == want, "word %u (%s, %s): %d, want %d", i, forms[i], readings[i], rc, want);
        if (i < 64) /* three reads: the header, two directory words, the bucket */
            CHECK(reads <= 3 && read_bytes <= 128 + 8 + 512 && max_read <= 512);
        rc = find(&out, h, forms[i], "べつのよみ"); /* another reading: only a note without one matches */
        other_reading += rc != (kind[i] == AS_FORM ? AFV_INDEX_FORM : AFV_INDEX_NONE);
    }
    CHECK(wrong == 0 && other_reading == 0, "%u %u", wrong, other_reading);
    /* another request's hash: not this index (unknown, not "not there") */
    CHECK(find(&out, h ^ 1, forms[0], readings[0]) == AFV_INDEX_BAD);
    CHECK(find(&out, 0, forms[0], readings[0]) == AFV_INDEX_PAIR); /* 0: not checked */
    /* no false positives among a million words of no note (64-bit keys: about 1e-13 expected) */
    for (unsigned i = 0; i < 1000000; i++) {
        char form[160], reading[160];
        make_word(N + i, form, reading, 96);
        strncat(form, "x", sizeof(form) - strlen(form) - 1);
        false_pos += find(&out, h, form, reading) > 0;
    }
    CHECK(false_pos == 0);
    printf("measure: %u notes: %u keys, %u bits, largest bucket %u, %llu B; 1,000,000 absent words: %u found\n", N,
           st.keys, st.bits, st.largest, (unsigned long long)st.bytes, false_pos);
    {
        uint32_t n = get32(out.data + AFV_INDEX_H_KEYS), bits = get32(out.data + AFV_INDEX_H_BITS);
        const uint8_t *keys = out.data + AFV_INDEX_HEADER + 4 * ((1u << bits) + 1);
        for (uint32_t i = 1; i < n; i++)
            CHECK(get64(keys + 8 * i) > get64(keys + 8 * (i - 1)));
    }
    free(out.data);
    /* only the Lapis note type: the Vocab notes go */
    {
        static const char *const types[] = {"LAPIS"};
        only_lapis = request_of("Expression", "ExpressionReading", types, 1);
        p.request = &only_lapis;
        REQUIRE(build(notes, N, 0, 1, &p, &out, &st) == 0);
        CHECK(st.keyed == N - 2 * (N / 8), "%u", st.keyed);
        h = afv_index_request_hash(&only_lapis);
        for (unsigned i = 0; i < N; i += 7)
            CHECK(find(&out, h, forms[i], readings[i]) ==
                  (kind[i] == AS_PAIR ? AFV_INDEX_PAIR : i % 8 == 4 ? AFV_INDEX_FORM : AFV_INDEX_NONE), "word %u", i);
        free(out.data);
    }
    free_notes(notes, N);
    free(kind);
    free(forms);
    free(readings);
}

/* The same notes in a memory too small for their keys: with rewind the file is the same (more
 * passes); without, it keeps what fitted and says so. */
static void test_small_memory_gives_the_same_file(void)
{
    enum { N = 50000 };
    Note *notes = calloc(N, sizeof(Note));
    char form[128], reading[128];
    AfvIndexParams p = params();
    AfvIndexStats one, many, some;
    AfvIndexInfo info;
    Sink a, b, c;
    size_t small = afv_index_min_mem() + 8u * 4096u;
    REQUIRE(notes != NULL);
    for (unsigned i = 0; i < N; i++)
        word_note(i, &notes[i], form, reading);
    REQUIRE(build(notes, N, 0, 1, &p, &a, &one) == 0);
    REQUIRE(build(notes, N, small, 1, &p, &b, &many) == 0);
    CHECK(one.passes == 1 && many.passes > 2 && many.exact && !many.lost);
    CHECK(a.size == b.size && !memcmp(a.data, b.data, a.size));
    CHECK(many.mem_peak <= small && one.mem_peak > small);
    printf("measure: %u notes, one pass: memory peak %zu B; in %zu B: %u passes, peak %zu B, the same %zu B\n", N,
           one.mem_peak, small, many.passes, many.mem_peak, b.size);
    REQUIRE(build(notes, N, small, 0, &p, &c, &some) == 0);
    CHECK(!some.exact && some.lost > 0 && some.passes == 1 && some.keys + some.lost == one.keys);
    REQUIRE(check_file(&c, &info) == 0);
    CHECK(info.flags == 0 && info.lost == some.lost);
    free(a.data);
    free(b.data);
    free(c.data);
    /* the minimum itself, and a block that is not 8-byte aligned */
    {
        uint8_t *mem = xmalloc(afv_index_min_mem() + 8);
        Source src = {notes, N, 0, 0, 0, 0};
        AfvIndexSource s = {&src, src_next, src_rewind};
        AfvIndexSink k = {&b, sink_write};
        memset(&b, 0, sizeof(b));
        CHECK(afv_index_build(mem, afv_index_min_mem(), &p, &s, &k, &many) == 0 && many.exact && many.passes > 2 &&
              many.mem_peak == afv_index_min_mem());
        CHECK(b.size == one.bytes);
        free(b.data);
        memset(&b, 0, sizeof(b));
        src.i = 0;
        CHECK(afv_index_build(mem + 3, afv_index_min_mem() + 5, &p, &s, &k, &many) == 0 && many.exact);
        CHECK(b.size == one.bytes);
        free(b.data);
        free(mem);
    }
    free_notes(notes, N);
}

static void test_caps(void)
{
    enum { N = 1000 };
    Note *notes = calloc(N + 70, sizeof(Note));
    char form[128], reading[128];
    AfvIndexParams p = params();
    AfvIndexStats st, all;
    AfvIndexInfo info;
    Sink capped, full;
    uint64_t h = afv_index_request_hash(&lapis_request);
    REQUIRE(notes != NULL);
    for (unsigned i = 0; i < N; i++)
        word_note(i * 8, &notes[i], form, reading); /* Lapis notes with readings */
    p.max_keys = 100;
    REQUIRE(build(notes, N, 0, 1, &p, &capped, &st) == 0);
    p.max_keys = 0;
    REQUIRE(build(notes, N, 0, 1, &p, &full, &all) == 0);
    CHECK(st.keys == 100 && st.over_cap == all.keys - 100 && st.bits == all.bits);
    REQUIRE(check_file(&capped, &info) == 0);
    CHECK(info.over_cap == st.over_cap);
    {
        const uint8_t *k = capped.data + AFV_INDEX_HEADER + 4 * ((1u << st.bits) + 1);
        const uint8_t *f = full.data + AFV_INDEX_HEADER + 4 * ((1u << all.bits) + 1);
        CHECK(!memcmp(k, f, 800) && get64(k + 8 * 99) < get64(f + 8 * 100)); /* the smallest kept */
    }
    free(capped.data);
    free(full.data);
    /* a bucket keeps its 64 smallest: 70 readings of one form share its key's top 32 bits, one
     * bucket (of 8: bits_for(70) is 3) */
    for (unsigned i = 0; i < 70; i++) {
        char r[32];
        snprintf(r, sizeof(r), "よみ%u", i);
        notes[N + i] = lapis_note("錦", r); /* no other word's form */
    }
    REQUIRE(build(notes + N, 70, 0, 1, &p, &full, &st) == 0);
    CHECK(st.keyed == 70 && st.bits == 3 && st.over_bucket == 6 && st.largest == AFV_INDEX_MAX_BUCKET && st.keys == 64);
    REQUIRE(check_file(&full, &info) == 0);
    CHECK(info.over_bucket == 6);
    {
        int found = 0;
        uint64_t cut = get64(full.data + AFV_INDEX_HEADER + 4 * 9 + 8 * 63);
        for (unsigned i = 0; i < 70; i++) {
            char r[32];
            AfvIndexKeys k;
            int rc;
            snprintf(r, sizeof(r), "よみ%u", i);
            REQUIRE(afv_index_keys("錦", r, &k) == 0 && k.has_pair);
            rc = find(&full, h, "錦", r);
            found += rc == AFV_INDEX_PAIR;
            CHECK((k.pair <= cut) == (rc == AFV_INDEX_PAIR) && reads <= 3 && read_bytes <= 128 + 8 + 512);
        }
        CHECK(found == 64);
    }
    free(full.data);
    free_notes(notes, N + 70);
}

static void test_empty_and_odd_notes(void)
{
    Note notes[8];
    const char *const one[] = {"Expression"};
    AfvIndexParams p = params();
    AfvIndexStats st;
    AfvIndexInfo info;
    AfvIndexRequest r;
    Sink out;
    char big[AFV_INDEX_FIELD_MAX + 2];
    uint64_t h = afv_index_request_hash(&lapis_request);
    /* no notes: a header and two directory words */
    REQUIRE(build(NULL, 0, 0, 1, &p, &out, &st) == 0);
    CHECK(st.keys == 0 && st.bits == 0 && out.size == AFV_INDEX_HEADER + 8);
    CHECK(check_file(&out, &info) == 0 && find(&out, h, "猫", "ねこ") == AFV_INDEX_NONE);
    free(out.data);
    memset(big, 'x', sizeof(big) - 1);
    big[sizeof(big) - 1] = '\0';
    notes[0] = lapis_note("<img src=\"neko.jpg\">", "ねこ");          /* a picture: no key */
    notes[1] = lapis_note("", "ねこ");                               /* empty: no key */
    notes[2] = lapis_note(big, "x");                                 /* too long: no key */
    notes[3] = lapis_note("犬", big);                                /* its reading too long: no key */
    notes[4] = (Note){LAPIS, lapis, 22, strdup("猫"), strlen("猫")}; /* one field of 22: the form alone */
    notes[5] = (Note){OTHER, one, 1, strdup("鳥"), strlen("鳥")};    /* no reading field at all */
    notes[6] = lapis_note("&nbsp;", "");                             /* whitespace only: no key */
    notes[7] = (Note){LAPIS, lapis, 22, NULL, 0};                    /* no fields */
    REQUIRE(build(notes, 8, 0, 1, &p, &out, &st) == 0);
    CHECK(st.notes == 8 && st.keyed == 2 && st.too_long == 2 && st.keys == 2, "%u %u %u", st.keyed, st.too_long, st.keys);
    CHECK(find(&out, h, "猫", "ねこ") == AFV_INDEX_FORM && find(&out, h, "鳥", "とり") == AFV_INDEX_FORM);
    CHECK(find(&out, h, "犬", "x") == AFV_INDEX_NONE);
    free(out.data);
    /* no reading field (every note a form key), and a key field no type has */
    r = request_of("Expression", NULL, NULL, 0);
    p.request = &r;
    notes[7] = lapis_note("水", "みず");
    REQUIRE(build(notes + 7, 1, 0, 1, &p, &out, &st) == 0);
    CHECK(st.keys == 1 && find(&out, afv_index_request_hash(&r), "水", "みず") == AFV_INDEX_FORM);
    REQUIRE(check_file(&out, &info) == 0);
    CHECK(!info.reading_name[0] && info.request_hash == afv_index_request_hash(&r));
    free(out.data);
    r = request_of("Vocab", "", NULL, 0);
    REQUIRE(build(notes + 7, 1, 0, 1, &p, &out, &st) == 0);
    CHECK(st.keyed == 0 && st.keys == 0);
    free(out.data);
    /* a long name is cut in the header at a character's start */
    r = request_of("ＥｘｐｒｅｓｓｉｏｎＥｘ", "x", NULL, 0); /* 10 3-byte characters */
    REQUIRE(build(notes + 7, 1, 0, 1, &p, &out, &st) == 0);
    REQUIRE(check_file(&out, &info) == 0);
    CHECK(strlen(info.key_name) == 21 && !memcmp(info.key_name, r.key, 21), "%s", info.key_name);
    free(out.data);
    for (int i = 0; i < 8; i++)
        free(notes[i].flds);
}

static void test_errors(void)
{
    enum { N = 5000 };
    Note *notes = calloc(N, sizeof(Note));
    char form[128], reading[128];
    AfvIndexParams p = params();
    AfvIndexStats st;
    Sink out;
    Source src;
    AfvIndexSource s;
    AfvIndexSink k = {&out, sink_write};
    static uint8_t mem[1 << 20];
    REQUIRE(notes != NULL);
    for (unsigned i = 0; i < N; i++)
        word_note(i, &notes[i], form, reading);
    /* the source's error */
    src = (Source){notes, N, 0, 100, 0, 0};
    s = (AfvIndexSource){&src, src_next, src_rewind};
    memset(&out, 0, sizeof(out));
    CHECK(afv_index_build(mem, sizeof(mem), &p, &s, &k, &st) < 0);
    free(out.data);
    /* every write that fails */
    for (int fail = 1; fail <= 4; fail++) {
        src = (Source){notes, N, 0, 0, 0, 0};
        memset(&out, 0, sizeof(out));
        out.fail_at = fail;
        CHECK(afv_index_build(mem, sizeof(mem), &p, &s, &k, &st) < 0, "write %d", fail);
        free(out.data);
    }
    /* memory under the minimum; no request */
    src = (Source){notes, N, 0, 0, 0, 0};
    memset(&out, 0, sizeof(out));
    CHECK(afv_index_build(mem, afv_index_min_mem() - 1, &p, &s, &k, &st) < 0);
    p.request = NULL;
    CHECK(afv_index_build(mem, sizeof(mem), &p, &s, &k, &st) < 0);
    p = params();
    free(out.data);
    /* the notes changed between two passes */
    src = (Source){notes, N, 0, 0, 0, 1};
    memset(&out, 0, sizeof(out));
    CHECK(afv_index_build(mem, afv_index_min_mem() + 8 * 1024, &p, &s, &k, &st) < 0);
    free(out.data);
    free_notes(notes, N);
}

/* ---------------- the push API, as the engine drives it ---------------- */

/* The engine's way (docs/duplicate-index.md, "Building it"): every note type first, then the notes of
 * each type the build said 1 to, type after type, in passes. */
typedef struct {
    Note *notes;
    size_t n;
    int64_t types[8];
    const char *names[8];
    int n_types;
} Collection;

static void collection_of(Collection *c, Note *notes, size_t n)
{
    memset(c, 0, sizeof(*c));
    c->notes = notes;
    c->n = n;
    for (size_t i = 0; i < n; i++) {
        int k = 0;
        while (k < c->n_types && c->types[k] != notes[i].type)
            k++;
        if (k == c->n_types && k < 8) {
            c->types[k] = notes[i].type;
            c->names[k] = joined(notes[i].names, notes[i].n_names);
            c->n_types++;
        }
    }
}

/* One pass as the engine makes it; the note types given again only when again_types. */
static int engine_pass(AfvIndexBuild *b, const Collection *c, int again_types, int *given)
{
    int64_t id;
    *given = 0;
    if (again_types)
        for (int k = 0; k < c->n_types; k++)
            if (afv_index_notetype(b, c->types[k], type_name(c->types[k]), c->names[k]) < 0)
                return -1;
    for (int i = 0; afv_index_indexed(b, i, &id); i++)
        for (size_t j = 0; j < c->n; j++)
            if (c->notes[j].type == id) {
                if (afv_index_note(b, id, c->notes[j].flds, c->notes[j].len) < 0)
                    return -1;
                ++*given;
            }
    return 0;
}

static void test_push_api_per_note_type(void)
{
    enum { N = 20000 };
    Note *notes = calloc(N, sizeof(Note));
    char form[128], reading[128];
    Collection col;
    AfvIndexParams p = params();
    AfvIndexStats pulled, pushed;
    Sink a, b;
    REQUIRE(notes != NULL);
    for (unsigned i = 0; i < N; i++)
        word_note(i, &notes[i], form, reading);
    collection_of(&col, notes, N);
    REQUIRE(col.n_types == 3); /* Lapis, Vocab, Basic */
    REQUIRE(build(notes, N, 0, 1, &p, &a, &pulled) == 0);
    for (int small = 0; small <= 1; small++) {
        size_t size = small ? afv_index_min_mem() + 8u * 2048u : afv_index_mem_for(N);
        uint8_t *mem = xmalloc(size + 3);
        AfvIndexSink sink = {&b, sink_write};
        AfvIndexBuild *build_ = afv_index_begin(mem + 3, size, &p, &sink); /* any alignment */
        int passes = 0, rc, given, n_indexed = 0;
        int64_t id;
        memset(&b, 0, sizeof(b));
        REQUIRE(build_ != NULL);
        /* the first pass's note types: Basic has no Expression field, so its notes are skipped */
        for (int k = 0; k < col.n_types; k++)
            CHECK(afv_index_notetype(build_, col.types[k], type_name(col.types[k]), col.names[k]) ==
                  (col.types[k] != BASIC));
        CHECK(afv_index_notetype(build_, LAPIS, "Lapis", col.names[0]) == 1); /* again: a lookup */
        while (afv_index_indexed(build_, n_indexed, &id))
            n_indexed++;
        CHECK(n_indexed == 2 && !afv_index_indexed(build_, -1, &id));
        /* a Basic note given all the same is ignored and not counted */
        CHECK(afv_index_note(build_, BASIC, notes[6].flds, notes[6].len) == 0);
        CHECK(afv_index_note(build_, 999, "x", 1) == 0);
        do {
            CHECK(engine_pass(build_, &col, passes > 0 && passes % 2, &given) == 0);
            CHECK(given == N - N / 8);
            passes++;
        } while ((rc = afv_index_end_pass(build_, 0, &pushed)) == AFV_INDEX_AGAIN && passes < 300);
        CHECK(rc == 0 && pushed.exact && pushed.passes == (uint32_t)passes && (small ? passes > 2 : passes == 1),
              "small %d: rc %d, %d passes", small, rc, passes);
        CHECK(pushed.notes == N - N / 8 && pushed.keyed == pulled.keyed && pushed.keys == pulled.keys);
        CHECK(b.size == a.size && !memcmp(a.data, b.data, a.size), "small %d: the same file", small);
        CHECK(pushed.mem_peak <= size + 3);
        /* over: every call says so */
        CHECK(afv_index_note(build_, LAPIS, notes[0].flds, notes[0].len) < 0);
        CHECK(afv_index_notetype(build_, LAPIS, "Lapis", col.names[0]) < 0);
        CHECK(afv_index_end_pass(build_, 0, &pushed) < 0);
        afv_index_abort(build_); /* (nothing to do) */
        if (small)
            printf("measure: the engine's way, per note type, in %zu B: %d passes, the same %zu B as one pass\n", size,
                   passes, b.size);
        free(b.data);
        free(mem);
    }
    free(a.data);
    free_notes(notes, N);
}

static void test_push_api_errors(void)
{
    enum { N = 6000 };
    Note *notes = calloc(N, sizeof(Note));
    char form[128], reading[128];
    Collection col;
    AfvIndexParams p = params();
    AfvIndexStats st;
    Sink out;
    AfvIndexSink sink = {&out, sink_write};
    size_t size = afv_index_min_mem() + 8u * 1024u;
    uint8_t *mem = xmalloc(afv_index_mem_for(N));
    AfvIndexBuild *b;
    int given, rc;
    REQUIRE(notes != NULL);
    for (unsigned i = 0; i < N; i++)
        word_note(i, &notes[i], form, reading);
    collection_of(&col, notes, N);
    /* no memory, no request, no sink, no build */
    CHECK(!afv_index_begin(mem, afv_index_min_mem() - 1, &p, &sink));
    CHECK(!afv_index_begin(NULL, size, &p, &sink) && !afv_index_begin(mem, size, NULL, &sink));
    CHECK(!afv_index_begin(mem, size, &p, NULL));
    CHECK(afv_index_note(NULL, 1, "x", 1) < 0 && afv_index_notetype(NULL, 1, "a", "b") < 0 &&
          afv_index_end_pass(NULL, 0, &st) < 0);
    afv_index_abort(NULL);
    /* a note type of the index that the first pass did not have: the build fails */
    memset(&out, 0, sizeof(out));
    REQUIRE((b = afv_index_begin(mem, size, &p, &sink)) != NULL);
    CHECK(afv_index_notetype(b, LAPIS, "Lapis", col.names[0]) == 1);
    CHECK(engine_pass(b, &col, 0, &given) == 0);
    REQUIRE(afv_index_end_pass(b, 0, &st) == AFV_INDEX_AGAIN);
    CHECK(afv_index_notetype(b, VOCAB, "Vocab", "expression\x1fMeaning") < 0);
    CHECK(afv_index_note(b, LAPIS, notes[0].flds, notes[0].len) < 0 && afv_index_end_pass(b, 0, &st) < 0);
    free(out.data);
    /* notes that changed between two passes: the build fails */
    memset(&out, 0, sizeof(out));
    REQUIRE((b = afv_index_begin(mem, size, &p, &sink)) != NULL);
    for (int k = 0; k < col.n_types; k++)
        afv_index_notetype(b, col.types[k], type_name(col.types[k]), col.names[k]);
    CHECK(engine_pass(b, &col, 0, &given) == 0);
    REQUIRE(afv_index_end_pass(b, 0, &st) == AFV_INDEX_AGAIN);
    col.n--; /* one note fewer */
    CHECK(engine_pass(b, &col, 0, &given) == 0);
    CHECK(afv_index_end_pass(b, 0, &st) < 0);
    col.n++;
    free(out.data);
    /* last: at the first pass, the keys that fitted; at a later one, the cells left counted as lost */
    for (int at = 0; at <= 1; at++) {
        memset(&out, 0, sizeof(out));
        REQUIRE((b = afv_index_begin(mem, size, &p, &sink)) != NULL);
        for (int k = 0; k < col.n_types; k++)
            afv_index_notetype(b, col.types[k], type_name(col.types[k]), col.names[k]);
        CHECK(engine_pass(b, &col, 0, &given) == 0);
        if (at) {
            REQUIRE(afv_index_end_pass(b, 0, &st) == AFV_INDEX_AGAIN);
            CHECK(engine_pass(b, &col, 0, &given) == 0);
        }
        rc = afv_index_end_pass(b, 1, &st);
        CHECK(rc == 0 && !st.exact && st.lost > 0 && st.keys + st.lost == st.keyed, "last at pass %d: %d %u %u %u",
              at + 1, rc, st.keys, st.lost, st.keyed);
        {
            AfvIndexInfo info;
            CHECK(check_file(&out, &info) == 0 && info.flags == 0 && info.lost == st.lost);
        }
        free(out.data);
    }
    /* more than AFV_INDEX_TYPES_MAX note types of the index */
    memset(&out, 0, sizeof(out));
    REQUIRE((b = afv_index_begin(mem, size, &p, &sink)) != NULL);
    for (int k = 0; k < (int)AFV_INDEX_TYPES_MAX; k++)
        if (afv_index_notetype(b, 1000 + k, "t", "Expression") != 1)
            break;
    CHECK(afv_index_notetype(b, 5000, "t", "Expression") < 0);
    CHECK(afv_index_end_pass(b, 0, &st) < 0);
    free(out.data);
    /* a note type the request does not name, one without the key field, a field named in other case */
    {
        static const char *const types[] = {"Lapis"};
        AfvIndexRequest r = request_of("expression", "EXPRESSIONREADING", types, 1);
        AfvIndexParams q = params();
        q.request = &r;
        memset(&out, 0, sizeof(out));
        REQUIRE((b = afv_index_begin(mem, size, &q, &sink)) != NULL);
        CHECK(afv_index_notetype(b, 1, "LAPIS", "Front\x1f" "Expression\x1f" "ExpressionReading") == 1);
        CHECK(afv_index_notetype(b, 2, "Vocab", "Expression") == 0);
        CHECK(afv_index_notetype(b, 3, "Lapis", "Front\x1f" "Back") == 0);
        CHECK(afv_index_notetype(b, 4, NULL, "Expression") == 0);
        CHECK(afv_index_notetype(b, 5, "Lapis", NULL) == 0 && afv_index_notetype(b, 6, "Lapis", "") == 0);
        CHECK(afv_index_notetype(b, 7, "Lapis", "Expressio\x1f" "ExpressionX\x1f" "Expression") == 1);
        CHECK(afv_index_note(b, 1, "x\x1f猫\x1fねこ", strlen("x\x1f猫\x1fねこ")) == 0);
        CHECK(afv_index_note(b, 7, "a\x1f" "b\x1f" "犬", strlen("a\x1f" "b\x1f" "犬")) == 0);
        CHECK(afv_index_note(b, 2, "鳥", strlen("鳥")) == 0);
        CHECK(afv_index_end_pass(b, 0, &st) == 0 && st.notes == 2 && st.keys == 2);
        CHECK(find(&out, afv_index_request_hash(&r), "猫", "ねこ") == AFV_INDEX_PAIR);
        CHECK(find(&out, afv_index_request_hash(&r), "犬", NULL) == AFV_INDEX_FORM);
        CHECK(find(&out, afv_index_request_hash(&r), "鳥", NULL) == AFV_INDEX_NONE);
        free(out.data);
    }
    free(mem);
    free_notes(notes, N);
}

/* ---------------- a damaged file never matches, never reads out of bounds ---------------- */

typedef struct {
    char form[128], reading[128];
    int want;
    AfvIndexKeys keys;
} Word;

static Word words[400];
static uint64_t words_hash;

static Sink damaged_fixture(void)
{
    Note notes[300];
    AfvIndexParams p = params();
    AfvIndexStats st;
    Sink out;
    for (unsigned i = 0; i < 300; i++) {
        int kind = word_note(i, &notes[i], words[i].form, words[i].reading);
        words[i].want = kind == AS_PAIR ? AFV_INDEX_PAIR : kind == AS_FORM ? AFV_INDEX_FORM : 0;
    }
    for (unsigned i = 300; i < 400; i++) { /* words of no note */
        make_word(100000 + i, words[i].form, words[i].reading, 96);
        words[i].want = AFV_INDEX_NONE;
    }
    for (unsigned i = 0; i < 400; i++)
        afv_index_keys(words[i].form, words[i].reading, &words[i].keys);
    words_hash = afv_index_request_hash(&lapis_request);
    memset(&out, 0, sizeof(out));
    if (build(notes, 300, 0, 1, &p, &out, &st) || st.bits != 5 || st.keys != 263)
        CHECK(0, "the fixture: %u bits, %u keys", st.bits, st.keys);
    for (unsigned i = 0; i < 300; i++)
        free(notes[i].flds);
    return out;
}

/* Every word: its true answer or "unknown" (BAD) or NONE, never a match it does not have, and
 * at most three reads within the file's 128 + 8 + 512 B. */
static int lookups_are_safe(const uint8_t *data, size_t size, int *bad)
{
    int ok = 1;
    *bad = 0;
    for (unsigned i = 0; i < 400; i++) {
        AfvIndexFile f = file_of(data, size);
        int rc = afv_index_lookup(&f, words_hash, &words[i].keys);
        ok &= rc == AFV_INDEX_BAD || rc == AFV_INDEX_NONE || rc == words[i].want;
        *bad += rc == AFV_INDEX_BAD;
        ok &= reads <= 3 && read_bytes <= 128 + 8 + 512;
    }
    return ok;
}

static void rewrite_check(uint8_t *hdr)
{
    AfvSha256 c;
    uint8_t d[32], zero = 0;
    afv_sha256_init(&c);
    afv_sha256_update(&c, &zero, 1);
    afv_sha256_update(&c, hdr, AFV_INDEX_H_CHECK);
    afv_sha256_final(&c, d);
    hdr[124] = d[3], hdr[125] = d[2], hdr[126] = d[1], hdr[127] = d[0];
}

static void test_damaged_files(void)
{
    Sink good = damaged_fixture();
    uint8_t *copy = xmalloc(good.size + 64);
    static uint8_t scratch[4096];
    AfvIndexFile f;
    int bad;
    REQUIRE(good.data != NULL);
    CHECK(lookups_are_safe(good.data, good.size, &bad) && bad == 0);
    /* every truncation, and a byte too many: all "unknown" */
    for (size_t n = 0; n <= good.size + 1; n++) {
        if (n == good.size)
            continue;
        memcpy(copy, good.data, good.size);
        copy[good.size] = 0;
        CHECK(lookups_are_safe(copy, n, &bad) && bad == 400, "%zu bytes: %d bad", n, bad);
        f = file_of(copy, n);
        CHECK(afv_index_check(&f, scratch, sizeof(scratch), NULL) == AFV_INDEX_BAD);
    }
    /* every byte of the header changed: magic, version, counts, bits, largest, flags, times, the
     * request, the names, the check */
    for (size_t at = 0; at < AFV_INDEX_HEADER; at++) {
        memcpy(copy, good.data, good.size);
        copy[at] ^= 0x01;
        CHECK(lookups_are_safe(copy, good.size, &bad) && bad == 400, "header byte %zu: %d bad", at, bad);
    }
    /* another version, its check right: not read; the same with version 1 reads again */
    memcpy(copy, good.data, good.size);
    copy[AFV_INDEX_H_VERSION] = 2;
    rewrite_check(copy);
    CHECK(lookups_are_safe(copy, good.size, &bad) && bad == 400);
    copy[AFV_INDEX_H_VERSION] = 1;
    rewrite_check(copy);
    CHECK(!memcmp(copy, good.data, good.size) && lookups_are_safe(copy, good.size, &bad) && bad == 0);
    /* another request's index, its check right: "unknown" for this client */
    copy[AFV_INDEX_H_REQUEST] ^= 1;
    rewrite_check(copy);
    CHECK(lookups_are_safe(copy, good.size, &bad) && bad == 400);
    /* every bit of the directory and the keys changed: never a false match; the check refuses
     * every change of the directory */
    {
        uint32_t bits = get32(good.data + AFV_INDEX_H_BITS);
        size_t dir_end = AFV_INDEX_HEADER + 4 * ((1u << bits) + 1);
        int refused = 0, total = 0;
        for (size_t at = AFV_INDEX_HEADER; at < good.size; at++)
            for (int bit = 0; bit < 8; bit++) {
                int no;
                memcpy(copy, good.data, good.size);
                copy[at] ^= (uint8_t)(1u << bit);
                CHECK(lookups_are_safe(copy, good.size, &bad), "byte %zu bit %d", at, bit);
                f = file_of(copy, good.size);
                no = afv_index_check(&f, scratch, sizeof(scratch), NULL) == AFV_INDEX_BAD;
                if (at < dir_end)
                    CHECK(no, "directory byte %zu bit %d", at, bit);
                else {
                    refused += no;
                    total++;
                }
            }
        /* a key's lower bits changed may keep it in order and in its bucket: the one change no check
         * sees (that key is then not found: a missed match, never a false one) */
        printf("measure: %d of %d one-bit changes of the keys refused by the whole-file check\n", refused, total);
    }
    /* a bucket out of order, a key in another bucket, the directory out of range */
    {
        uint32_t bits = get32(good.data + AFV_INDEX_H_BITS);
        size_t dir_at = AFV_INDEX_HEADER, keys_at = dir_at + 4 * ((1u << bits) + 1);
        for (uint32_t b = 0; b < (1u << bits); b++) {
            uint32_t d0 = get32(good.data + dir_at + 4 * b), d1 = get32(good.data + dir_at + 4 * b + 4);
            if (d1 - d0 < 2)
                continue;
            memcpy(copy, good.data, good.size);
            memcpy(copy + keys_at + 8 * d0, good.data + keys_at + 8 * (d0 + 1), 8);
            memcpy(copy + keys_at + 8 * (d0 + 1), good.data + keys_at + 8 * d0, 8);
            CHECK(lookups_are_safe(copy, good.size, &bad) && bad > 0, "bucket %u swapped", b);
            memcpy(copy, good.data, good.size);
            copy[keys_at + 8 * d0 + 7] ^= 0x80; /* the key's top bit: another bucket */
            CHECK(lookups_are_safe(copy, good.size, &bad) && bad > 0, "bucket %u moved", b);
        }
        memcpy(copy, good.data, good.size);
        copy[dir_at + 4] = 0xFF, copy[dir_at + 5] = 0xFF, copy[dir_at + 6] = 0xFF, copy[dir_at + 7] = 0x7F;
        CHECK(lookups_are_safe(copy, good.size, &bad) && bad > 0);
        memcpy(copy, good.data, good.size);
        memcpy(copy + dir_at + 4, copy + dir_at, 4); /* bucket 0 empty, bucket 1 holding its keys */
        CHECK(lookups_are_safe(copy, good.size, &bad) && bad > 0);
    }
    /* random damage: bytes changed, a range overwritten, random files, a good header over random bytes */
    for (int t = 0; t < 4000; t++) {
        size_t size = good.size;
        memcpy(copy, good.data, good.size);
        switch (t % 4) {
        case 0:
            for (int i = 0, k = 1 + (int)(next_rand() % 8); i < k; i++)
                copy[next_rand() % good.size] ^= (uint8_t)(1 + next_rand() % 255);
            break;
        case 1: {
            size_t at = AFV_INDEX_HEADER + next_rand() % (good.size - AFV_INDEX_HEADER), n = next_rand() % 64;
            for (size_t i = at; i < at + n && i < good.size; i++)
                copy[i] = (uint8_t)next_rand();
            break;
        }
        case 2:
            for (size_t i = 0; i < good.size; i++)
                copy[i] = (uint8_t)next_rand();
            size = next_rand() % (good.size + 64);
            break;
        default:
            for (size_t i = AFV_INDEX_HEADER; i < good.size; i++)
                copy[i] = (uint8_t)next_rand();
        }
        CHECK(lookups_are_safe(copy, size, &bad), "random damage %d", t);
        f = file_of(copy, size);
        afv_index_check(&f, scratch, 64 + next_rand() % 256, NULL);
    }
    free(copy);
    free(good.data);
}

/* ---------------- publishing (POSIX, with every call failing in turn) ---------------- */

static char dir[256];
static int fs_calls, fs_fail_at;

static int fail_now(void)
{
    return fs_fail_at && ++fs_calls == fs_fail_at;
}
static int t_create(void *ud, const char *path)
{
    (void)ud;
    return fail_now() ? -1 : open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
}
static int t_write(void *ud, int h, uint64_t off, const void *p, size_t n)
{
    (void)ud;
    if (fail_now())
        return -1;
    return pwrite(h, p, n, (off_t)off) == (ssize_t)n ? 0 : -1;
}
static int t_flush(void *ud, int h)
{
    (void)ud;
    return fail_now() ? -1 : fsync(h);
}
static int t_close(void *ud, int h)
{
    int rc = close(h);
    (void)ud;
    return fail_now() ? -1 : rc;
}
static int f_read(void *ctx, uint64_t off, void *dst, size_t n)
{
    return pread((int)(intptr_t)ctx, dst, n, (off_t)off) == (ssize_t)n ? 0 : -1;
}
static int t_open_read(void *ud, const char *path, AfvIndexFile *f)
{
    struct stat st;
    int fd;
    (void)ud;
    if (fail_now() || (fd = open(path, O_RDONLY)) < 0)
        return -1;
    if (fstat(fd, &st)) {
        close(fd);
        return -1;
    }
    *f = (AfvIndexFile){(void *)(intptr_t)fd, (uint64_t)st.st_size, f_read};
    return 0;
}
static void t_close_read(void *ud, AfvIndexFile *f)
{
    (void)ud;
    close((int)(intptr_t)f->ctx);
}
static int t_exists(void *ud, const char *path)
{
    struct stat st;
    (void)ud;
    if (fail_now())
        return -1;
    return stat(path, &st) == 0 ? 1 : errno == ENOENT ? 0 : -1;
}
static int t_remove(void *ud, const char *path)
{
    (void)ud;
    return fail_now() ? -1 : unlink(path);
}
static int t_rename(void *ud, const char *from, const char *to)
{
    struct stat st;
    (void)ud;
    if (fail_now() || stat(to, &st) == 0) /* as the Vita's: never over an existing file */
        return -1;
    return rename(from, to);
}
static int t_sync(void *ud)
{
    (void)ud;
    return fail_now() ? -1 : 0;
}
static const AfvIndexFs fs = {NULL, t_create, t_write, t_flush, t_close, t_open_read, t_close_read, t_exists,
                              t_remove, t_rename, t_sync};

/* What a client finds (docs/interface.md): <client>.idx, else <client>.idx.old. */
static long found_index(const char *path, const char *old);

/* The file at path: its keys (a valid index), 0 when there is none, -1 when it does not check. */
static long index_at(const char *path)
{
    static uint8_t scratch[4096];
    AfvIndexFile f;
    AfvIndexInfo info;
    struct stat st;
    long rc;
    int fd = open(path, O_RDONLY); /* not through t_open_read: no failure is injected here */
    if (fd < 0)
        return 0;
    if (fstat(fd, &st)) {
        close(fd);
        return -1;
    }
    f = (AfvIndexFile){(void *)(intptr_t)fd, (uint64_t)st.st_size, f_read};
    rc = afv_index_check(&f, scratch, sizeof(scratch), &info) == 0 ? (long)info.keys : -1;
    close(fd);
    return rc;
}

static long found_index(const char *path, const char *old)
{
    return access(path, F_OK) == 0 ? index_at(path) : index_at(old);
}

static int publish(Note *notes, size_t n, int fail_at, AfvIndexStats *st)
{
    static uint8_t mem[1 << 18];
    AfvIndexParams p = params();
    Source src = {notes, n, 0, 0, 0, 0};
    AfvIndexSource s = {&src, src_next, src_rewind};
    fs_calls = 0;
    fs_fail_at = fail_at;
    return afv_index_publish(&fs, dir, "rubi", mem, sizeof(mem), &p, &s, st);
}

static void test_publish(void)
{
    enum { N = 3000, OLD = 2000 };
    Note *notes = calloc(N, sizeof(Note));
    char form[128], reading[128], idx[300], tmp[300], old[300];
    AfvIndexParams p = params();
    AfvIndexStats st;
    static uint8_t mem[1 << 18];
    long old_keys, new_keys, at;
    int outcomes[2] = {0, 0}, calls = 0, k;
    REQUIRE(notes != NULL);
    snprintf(dir, sizeof(dir), "%s/afv-index-test-XXXXXX", getenv("TMPDIR") && *getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
    REQUIRE(mkdtemp(dir) != NULL);
    snprintf(idx, sizeof(idx), "%s/rubi.idx", dir);
    snprintf(tmp, sizeof(tmp), "%s/rubi.idx.tmp", dir);
    snprintf(old, sizeof(old), "%s/rubi.idx.old", dir);
    for (unsigned i = 0; i < N; i++)
        word_note(i, &notes[i], form, reading);
    /* the first index (there was none), then a second over it */
    REQUIRE(publish(notes, N, 0, &st) == 0);
    new_keys = st.keys;
    CHECK(index_at(idx) == new_keys && access(tmp, F_OK) != 0 && access(old, F_OK) != 0);
    REQUIRE(publish(notes, OLD, 0, &st) == 0);
    old_keys = st.keys;
    CHECK(index_at(idx) == old_keys && access(tmp, F_OK) != 0 && access(old, F_OK) != 0 && old_keys != new_keys);
    /* a bad client name, too little memory: nothing written */
    {
        Source src = {notes, N, 0, 0, 0, 0};
        AfvIndexSource s = {&src, src_next, src_rewind};
        fs_fail_at = 0;
        CHECK(afv_index_publish(&fs, dir, "Rubi", mem, sizeof(mem), &p, &s, &st) < 0);
        CHECK(afv_index_publish(&fs, dir, "../x", mem, sizeof(mem), &p, &s, &st) < 0);
        CHECK(afv_index_publish(&fs, dir, "rubi", mem, afv_index_min_mem() - 1, &p, &s, &st) < 0);
        CHECK(index_at(idx) == old_keys);
    }
    /* every file system call failing in turn, the old index there before each: a client then finds
     * the old index or the new one, never none and never a file that does not check */
    for (k = 1; k < 1000; k++) {
        int rc;
        CHECK(publish(notes, OLD, 0, &st) == 0 && index_at(idx) == old_keys && access(old, F_OK) != 0);
        rc = publish(notes, N, k, &st);
        calls = fs_calls;
        at = found_index(idx, old);
        CHECK(at == old_keys || at == new_keys, "call %d: %ld", k, at);
        CHECK(rc < 0 || at == new_keys, "call %d: rc %d with %ld", k, rc, at);
        if (calls < k) /* no call failed: the new one */
            break;
        outcomes[at == new_keys]++;
    }
    CHECK(k < 1000 && index_at(idx) == new_keys && access(tmp, F_OK) != 0 && access(old, F_OK) != 0);
    printf("measure: publish: %d file system calls; a failure at each left a client the old index %d times, the "
           "new one %d\n", calls, outcomes[0], outcomes[1]);
    CHECK(outcomes[0] > 5 && calls > 10);
    /* a publish stopped between its renames: only the .old (undone), or both (finished) */
    REQUIRE(rename(idx, old) == 0);
    CHECK(found_index(idx, old) == new_keys);
    CHECK(publish(notes, OLD, 0, &st) == 0 && index_at(idx) == old_keys && access(old, F_OK) != 0);
    {
        FILE *f = fopen(old, "wb"); /* a leftover beside the index */
        REQUIRE(f != NULL);
        fputs("not an index", f);
        fclose(f);
    }
    CHECK(publish(notes, N, 0, &st) == 0 && index_at(idx) == new_keys && access(old, F_OK) != 0);
    /* the push API: an aborted publication leaves the index as it was and no .tmp; a finished one
     * replaces it */
    {
        Collection col;
        AfvIndexBuild *b;
        int given, rc;
        collection_of(&col, notes, OLD);
        fs_fail_at = 0;
        CHECK(!afv_index_publish_begin(mem, sizeof(mem), &p, &fs, dir, "Rubi") &&
              !afv_index_publish_begin(mem, afv_index_min_mem() - 1, &p, &fs, dir, "rubi"));
        REQUIRE((b = afv_index_publish_begin(mem, sizeof(mem), &p, &fs, dir, "rubi")) != NULL);
        CHECK(access(tmp, F_OK) == 0);
        for (int t = 0; t < col.n_types; t++)
            afv_index_notetype(b, col.types[t], type_name(col.types[t]), col.names[t]);
        CHECK(engine_pass(b, &col, 0, &given) == 0);
        afv_index_abort(b);
        CHECK(access(tmp, F_OK) != 0 && index_at(idx) == new_keys);
        CHECK(afv_index_end_pass(b, 0, &st) < 0);
        REQUIRE((b = afv_index_publish_begin(mem, sizeof(mem), &p, &fs, dir, "rubi")) != NULL);
        for (int t = 0; t < col.n_types; t++)
            afv_index_notetype(b, col.types[t], type_name(col.types[t]), col.names[t]);
        do
            CHECK(engine_pass(b, &col, 0, &given) == 0);
        while ((rc = afv_index_end_pass(b, 0, &st)) == AFV_INDEX_AGAIN);
        CHECK(rc == 0 && index_at(idx) == old_keys && st.keys == (uint32_t)old_keys && access(tmp, F_OK) != 0 &&
              access(old, F_OK) != 0);
    }
    unlink(idx);
    unlink(tmp);
    unlink(old);
    rmdir(dir);
    free_notes(notes, N);
}

/* ---------------- main ---------------- */

static const struct {
    const char *name;
    void (*fn)(void);
} tests[] = {
    {"sha256_vectors", test_sha256_vectors},
    {"requests", test_requests},
    {"normalisation_cases", test_normalisation_cases},
    {"plain_words_are_their_escaped_fields", test_plain_words_are_their_escaped_fields},
    {"known_keys", test_known_keys},
    {"every_key_is_found_and_absent_ones_are_not", test_every_key_is_found_and_absent_ones_are_not},
    {"small_memory_gives_the_same_file", test_small_memory_gives_the_same_file},
    {"caps", test_caps},
    {"empty_and_odd_notes", test_empty_and_odd_notes},
    {"errors", test_errors},
    {"push_api_per_note_type_gives_the_same_file", test_push_api_per_note_type},
    {"push_api_errors", test_push_api_errors},
    {"damaged_files_never_match_never_read_out_of_bounds", test_damaged_files},
    {"publish_leaves_the_old_index_or_none_never_a_partial_one", test_publish},
};

int main(int argc, char **argv)
{
    int failed = 0;
    lapis_request = request_of("Expression", "ExpressionReading", NULL, 0);
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        int before = failures;
        if (argc > 1 && !strstr(tests[i].name, argv[1]))
            continue;
        current = tests[i].name;
        tests[i].fn();
        printf("%-60s %s\n", tests[i].name, failures == before ? "ok" : "FAILED");
        failed += failures != before;
    }
    printf("%d checks, %d failed in %d test(s)\n", checks, failures, failed);
    return failed ? 1 : 0;
}
