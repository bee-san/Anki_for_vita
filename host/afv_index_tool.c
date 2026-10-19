/* afv-index: the duplicate index's C code on the host (src/index/afv_index.h), for its tests
 * (tests/index/test_afv_index.py) and measurements (docs/duplicate-index.md).
 *
 *   afv-index build NOTES OUT [--mem BYTES] [--built-ms MS] [--max-keys N] [--no-rewind]
 *       the index of a notes stream (tools/afv_index.py notes COLLECTION REQUEST NOTES) with the
 *       app's builder, in BYTES of memory (default: what the notes need, one pass); prints its
 *       stats as JSON with the build's time and the memory's peak
 *   afv-index publish NOTES DIR CLIENT [--mem BYTES]   the same, published as DIR/CLIENT.idx (POSIX)
 *   afv-index find INDEX FORM [READING] [--request REQUEST]   pair / form / none / missing / bad / nokey
 *   afv-index keys FORM [READING]           a client's keys, in hex ("nokey" without one)
 *   afv-index check INDEX [SCRATCH]         the whole-file check (exit 1 when it fails)
 *   afv-index request REQUEST               the request as the app reads it, and its hash
 *   afv-index norm [--reading] TEXT...      each field's HTML normalised, one per line
 *   afv-index bench INDEX WORDS [ROUNDS]    lookup time: WORDS has "form\treading" lines
 *
 * The notes are read from the stream one at a time (the build's own memory is the block given). */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "afv_index.h"

static double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

/* ---------------- files (POSIX) ---------------- */

static int fd_read(void *ctx, uint64_t off, void *dst, size_t n)
{
    int fd = (int)(intptr_t)ctx;
    uint8_t *p = dst;
    while (n) {
        ssize_t got = pread(fd, p, n, (off_t)off);
        if (got < 0 && errno == EINTR)
            continue;
        if (got <= 0)
            return -1;
        p += got;
        off += (uint64_t)got;
        n -= (size_t)got;
    }
    return 0;
}

static int open_index(const char *path, AfvIndexFile *f)
{
    struct stat st;
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return -1;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode)) {
        close(fd);
        return -1;
    }
    *f = (AfvIndexFile){(void *)(intptr_t)fd, (uint64_t)st.st_size, fd_read};
    return 0;
}

static void close_index(AfvIndexFile *f)
{
    close((int)(intptr_t)f->ctx);
}

static int fd_write(int fd, uint64_t off, const void *p, size_t n)
{
    const uint8_t *b = p;
    while (n) {
        ssize_t w = pwrite(fd, b, n, (off_t)off);
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0)
            return -1;
        b += w;
        off += (uint64_t)w;
        n -= (size_t)w;
    }
    return 0;
}

static char *read_file(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    char *buf = NULL;
    long n;
    if (!f)
        return NULL;
    if (fseek(f, 0, SEEK_END) == 0 && (n = ftell(f)) >= 0 && fseek(f, 0, SEEK_SET) == 0 &&
        (buf = malloc((size_t)n + 1)) != NULL && fread(buf, 1, (size_t)n, f) == (size_t)n) {
        buf[n] = '\0';
        *len = (size_t)n;
    } else {
        free(buf);
        buf = NULL;
    }
    fclose(f);
    return buf;
}

/* ---------------- the notes stream ---------------- */

#define MAX_TYPES 4096

typedef struct {
    int64_t id;
    char *name;
    char *fields; /* the field names joined by 0x1F */
} Type;

typedef struct {
    FILE *f;
    long first;   /* the first record's offset */
    uint64_t mod;
    AfvIndexRequest request;
    Type types[MAX_TYPES];
    int n_types;
    char *flds;
    size_t cap;
} Stream;

static int get_bytes(FILE *f, void *p, size_t n)
{
    return fread(p, 1, n, f) == n ? 0 : -1;
}

static int get_u32(FILE *f, uint32_t *v)
{
    uint8_t b[4];
    if (get_bytes(f, b, 4))
        return -1;
    *v = (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
    return 0;
}

static int get_i64(FILE *f, int64_t *v)
{
    uint8_t b[8];
    uint64_t u = 0;
    if (get_bytes(f, b, 8))
        return -1;
    for (int i = 7; i >= 0; i--)
        u = u << 8 | b[i];
    *v = (int64_t)u;
    return 0;
}

static char *get_str(FILE *f)
{
    uint32_t n;
    char *s;
    if (get_u32(f, &n) || n > (1u << 24) || !(s = malloc((size_t)n + 1)))
        return NULL;
    if (get_bytes(f, s, n)) {
        free(s);
        return NULL;
    }
    s[n] = '\0';
    return s;
}

static Type *type_by_id(Stream *s, int64_t id)
{
    for (int i = 0; i < s->n_types; i++)
        if (s->types[i].id == id)
            return &s->types[i];
    return NULL;
}

static int stream_open(Stream *s, const char *path)
{
    uint8_t magic[9];
    int64_t mod;
    char *req;
    uint32_t n;
    int rc;
    memset(s, 0, sizeof(*s));
    if (!(s->f = fopen(path, "rb")) || get_bytes(s->f, magic, 9) || memcmp(magic, "AFVNOTES1", 9) ||
        get_i64(s->f, &mod) || get_u32(s->f, &n) || n > AFV_INDEX_REQUEST_MAX || !(req = malloc(n ? n : 1)) ||
        get_bytes(s->f, req, n))
        return -1;
    s->mod = (uint64_t)mod;
    rc = afv_index_request_parse(req, n, &s->request);
    free(req);
    if (rc < 0)
        return -2;
    s->first = ftell(s->f);
    return 0;
}

static int stream_next(void *ud, AfvIndexNote *note)
{
    Stream *s = ud;
    for (;;) {
        int tag = fgetc(s->f);
        int64_t id;
        uint32_t n;
        Type *t;
        if (tag == 'E')
            return 0;
        if (tag == 'T') {
            char *name;
            if (get_i64(s->f, &id) || !(name = get_str(s->f)) || get_u32(s->f, &n) || n > 1000)
                return -1;
            if ((t = type_by_id(s, id)) != NULL) { /* a rewind's pass meets the same records again */
                free(name);
                for (uint32_t i = 0; i < n; i++) {
                    char *skip = get_str(s->f);
                    if (!skip)
                        return -1;
                    free(skip);
                }
                continue;
            }
            if (s->n_types >= MAX_TYPES)
                return -1;
            t = &s->types[s->n_types++];
            t->id = id;
            t->name = name;
            if (!(t->fields = calloc(1, 1)))
                return -1;
            for (uint32_t i = 0; i < n; i++) { /* joined by 0x1F */
                char *f = get_str(s->f), *joined;
                size_t have = strlen(t->fields), add;
                if (!f)
                    return -1;
                add = strlen(f);
                if (!(joined = realloc(t->fields, have + add + 2))) {
                    free(f);
                    return -1;
                }
                t->fields = joined;
                if (i)
                    t->fields[have++] = 0x1F;
                memcpy(t->fields + have, f, add + 1);
                free(f);
            }
            continue;
        }
        if (tag != 'N' || get_i64(s->f, &id) || get_u32(s->f, &n) || !(t = type_by_id(s, id)))
            return -1;
        if (n > s->cap) {
            char *p = realloc(s->flds, n);
            if (!p)
                return -1;
            s->flds = p;
            s->cap = n;
        }
        if (n && get_bytes(s->f, s->flds, n))
            return -1;
        *note = (AfvIndexNote){t->id, t->name, t->fields, s->flds, n};
        return 1;
    }
}

static int stream_rewind(void *ud)
{
    Stream *s = ud;
    return fseek(s->f, s->first, SEEK_SET);
}

static void stream_close(Stream *s)
{
    for (int i = 0; i < s->n_types; i++) {
        free(s->types[i].fields);
        free(s->types[i].name);
    }
    free(s->flds);
    if (s->f)
        fclose(s->f);
}

/* ---------------- the build ---------------- */

static int sink_write(void *ud, uint64_t off, const void *p, size_t n)
{
    return fd_write((int)(intptr_t)ud, off, p, n);
}

/* POSIX file calls for afv_index_publish */
static int px_create(void *ud, const char *path)
{
    (void)ud;
    return open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
}
static int px_write(void *ud, int h, uint64_t off, const void *p, size_t n)
{
    (void)ud;
    return fd_write(h, off, p, n);
}
static int px_flush(void *ud, int h)
{
    (void)ud;
    return fsync(h);
}
static int px_close(void *ud, int h)
{
    (void)ud;
    return close(h);
}
static int px_open_read(void *ud, const char *path, AfvIndexFile *f)
{
    (void)ud;
    return open_index(path, f);
}
static void px_close_read(void *ud, AfvIndexFile *f)
{
    (void)ud;
    close_index(f);
}
static int px_exists(void *ud, const char *path)
{
    struct stat st;
    (void)ud;
    if (stat(path, &st) == 0)
        return 1;
    return errno == ENOENT ? 0 : -1;
}
static int px_remove(void *ud, const char *path)
{
    (void)ud;
    return unlink(path);
}
static int px_rename(void *ud, const char *from, const char *to)
{
    struct stat st;
    (void)ud;
    if (stat(to, &st) == 0) /* as the Vita's: never over an existing file */
        return -1;
    return rename(from, to);
}
static int px_sync(void *ud)
{
    (void)ud;
    sync();
    return 0;
}

static void print_stats(const AfvIndexStats *st, size_t mem, double seconds)
{
    struct rusage ru;
    getrusage(RUSAGE_SELF, &ru);
    printf("{\"notes\": %u, \"keyed\": %u, \"too_long\": %u, \"keys\": %u, \"bits\": %u, \"largest\": %u, "
           "\"over_cap\": %u, \"over_bucket\": %u, \"lost\": %u, \"passes\": %u, \"exact\": %d, \"bytes\": %llu, "
           "\"mem\": %zu, \"mem_peak\": %zu, \"seconds\": %.6f, \"max_rss_kib\": %ld}\n",
           st->notes, st->keyed, st->too_long, st->keys, st->bits, st->largest, st->over_cap, st->over_bucket, st->lost,
           st->passes, st->exact, (unsigned long long)st->bytes, mem, st->mem_peak, seconds, ru.ru_maxrss);
}

static int cmd_build(int argc, char **argv, int publish)
{
    Stream *s = calloc(1, sizeof(Stream));
    AfvIndexParams p;
    AfvIndexStats st;
    AfvIndexSource src;
    size_t mem_size = 0;
    int rewind = 1, rc, first_opt = publish ? 5 : 4;
    double t0, t1;
    void *mem;
    if (!s)
        return 2;
    memset(&p, 0, sizeof(p));
    for (int i = first_opt; i < argc; i++) {
        if (!strcmp(argv[i], "--mem") && i + 1 < argc)
            mem_size = strtoull(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--built-ms") && i + 1 < argc)
            p.built_ms = strtoull(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--max-keys") && i + 1 < argc)
            p.max_keys = (uint32_t)strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--no-rewind"))
            rewind = 0;
        else
            return fprintf(stderr, "build: unknown option %s\n", argv[i]), 2;
    }
    if ((rc = stream_open(s, argv[2])) < 0)
        return fprintf(stderr, "build: %s: %s\n", argv[2], rc == -2 ? "its request is not one" : "not a notes stream"),
               2;
    p.request = &s->request;
    p.source_mod_ms = s->mod;
    if (!mem_size) { /* one pass: count the notes first (the memory that holds all their keys) */
        AfvIndexNote n;
        uint32_t count = 0;
        while ((rc = stream_next(s, &n)) > 0)
            count++;
        if (rc < 0 || stream_rewind(s))
            return fprintf(stderr, "build: bad notes stream\n"), 2;
        mem_size = afv_index_mem_for(count);
    }
    if (!(mem = malloc(mem_size)))
        return fprintf(stderr, "build: no memory for %zu B\n", mem_size), 2;
    memset(mem, 0xA5, mem_size); /* touched: resident, as on the Vita */
    src = (AfvIndexSource){s, stream_next, rewind ? stream_rewind : NULL};
    t0 = now_s();
    if (publish) {
        AfvIndexFs fs = {NULL, px_create, px_write, px_flush, px_close, px_open_read, px_close_read, px_exists,
                         px_remove, px_rename, px_sync};
        rc = afv_index_publish(&fs, argv[3], argv[4], mem, mem_size, &p, &src, &st);
    } else {
        int fd = open(argv[3], O_WRONLY | O_CREAT | O_TRUNC, 0666);
        AfvIndexSink out = {(void *)(intptr_t)fd, sink_write};
        if (fd < 0)
            return fprintf(stderr, "build: cannot write %s\n", argv[3]), 2;
        rc = afv_index_build(mem, mem_size, &p, &src, &out, &st);
        if (close(fd) < 0)
            rc = -1;
    }
    t1 = now_s();
    if (rc < 0)
        return fprintf(stderr, "build: failed (%d)\n", rc), 1;
    print_stats(&st, mem_size, t1 - t0);
    free(mem);
    stream_close(s);
    free(s);
    return 0;
}

static const char *rc_name(int rc)
{
    switch (rc) {
    case AFV_INDEX_PAIR: return "pair";
    case AFV_INDEX_FORM: return "form";
    case AFV_INDEX_NONE: return "none";
    case AFV_INDEX_MISSING: return "missing";
    case AFV_INDEX_NOKEY: return "nokey";
    default: return "bad";
    }
}

/* --request REQUEST among argv[from..]: its hash (0 without one); -1 on exit 2 */
static int request_option(int argc, char **argv, int from, uint64_t *hash, int *last)
{
    *hash = 0;
    *last = argc;
    for (int i = from; i < argc; i++)
        if (!strcmp(argv[i], "--request") && i + 1 < argc) {
            AfvIndexRequest r;
            size_t len;
            char *json = read_file(argv[i + 1], &len);
            if (!json || afv_index_request_parse(json, len, &r) < 0) {
                free(json);
                fprintf(stderr, "%s: not a request\n", argv[i + 1]);
                return -1;
            }
            free(json);
            *hash = afv_index_request_hash(&r);
            *last = i;
            break;
        }
    return 0;
}

static int cmd_find(int argc, char **argv)
{
    AfvIndexFile f;
    AfvIndexKeys k;
    uint64_t hash;
    int last, rc;
    if (request_option(argc, argv, 4, &hash, &last) < 0)
        return 2;
    if (afv_index_keys(argv[3], last > 4 ? argv[4] : NULL, &k))
        rc = AFV_INDEX_NOKEY;
    else if (open_index(argv[2], &f))
        rc = AFV_INDEX_MISSING;
    else {
        rc = afv_index_lookup(&f, hash, &k);
        close_index(&f);
    }
    puts(rc_name(rc));
    return 0;
}

static int cmd_keys(int argc, char **argv)
{
    AfvIndexKeys k;
    if (afv_index_keys(argv[2], argc > 3 ? argv[3] : NULL, &k))
        puts("nokey");
    else if (k.has_pair)
        printf("%016llx %016llx\n", (unsigned long long)k.form, (unsigned long long)k.pair);
    else
        printf("%016llx -\n", (unsigned long long)k.form);
    return 0;
}

static int cmd_check(int argc, char **argv)
{
    AfvIndexFile f;
    AfvIndexInfo info;
    static uint8_t scratch[16384];
    int rc;
    if (open_index(argv[2], &f))
        return puts("missing"), 1;
    rc = afv_index_check(&f, scratch, argc > 3 ? (size_t)strtoul(argv[3], NULL, 0) : sizeof(scratch), &info);
    close_index(&f);
    if (rc)
        return puts("bad"), 1;
    printf("{\"keys\": %u, \"bits\": %u, \"largest\": %u, \"flags\": %u, \"notes\": %u, \"keyed\": %u, "
           "\"over_cap\": %u, \"over_bucket\": %u, \"lost\": %u, \"source_mod_ms\": %llu, \"built_ms\": %llu, "
           "\"request_hash\": \"%016llx\", \"key_name\": \"%s\", \"reading_name\": \"%s\"}\n",
           info.keys, info.bits, info.largest, info.flags, info.notes, info.keyed, info.over_cap, info.over_bucket,
           info.lost, (unsigned long long)info.source_mod_ms, (unsigned long long)info.built_ms,
           (unsigned long long)info.request_hash, info.key_name, info.reading_name);
    return 0;
}

/* The request as read (the fields JSON-escaped only for '"' and '\\': names hold no control character). */
static void json_str(const char *s)
{
    putchar('"');
    for (; *s; s++) {
        if (*s == '"' || *s == '\\')
            putchar('\\');
        putchar(*s);
    }
    putchar('"');
}

static int cmd_request(char **argv)
{
    AfvIndexRequest r;
    size_t len = 0;
    char *json = read_file(argv[2], &len);
    if (!json)
        return puts("missing"), 1;
    if (afv_index_request_parse(json, len, &r) < 0) {
        free(json);
        return puts("invalid"), 1;
    }
    free(json);
    printf("{\"key\": ");
    json_str(r.key);
    printf(", \"reading\": ");
    json_str(r.reading);
    printf(", \"notetypes\": [");
    for (int i = 0; i < r.n_notetypes; i++) {
        if (i)
            printf(", ");
        json_str(r.notetypes[i]);
    }
    printf("], \"hash\": \"%016llx\"}\n", (unsigned long long)afv_index_request_hash(&r));
    return 0;
}

static int cmd_norm(int argc, char **argv)
{
    int reading = 0;
    for (int i = 2; i < argc; i++) {
        size_t n;
        char *s;
        if (!strcmp(argv[i], "--reading")) {
            reading = 1;
            continue;
        }
        n = strlen(argv[i]);
        if (!(s = malloc(n + 1)))
            return 2;
        memcpy(s, argv[i], n + 1);
        n = afv_index_normalize(s, n, reading);
        fwrite(s, 1, n, stdout);
        putchar('\n');
        free(s);
    }
    return 0;
}

/* Lookups of every word in WORDS, ROUNDS times: the mean time of one with its open and close (the index
 * in the host's page cache: the host's figure, not the Vita's). */
static int cmd_bench(int argc, char **argv)
{
    FILE *f = fopen(argv[3], "r");
    char line[1024];
    static AfvIndexKeys keys[200000];
    int n = 0, rounds = argc > 4 ? atoi(argv[4]) : 10, hits[3] = {0, 0, 0}, bad = 0;
    double t0, t1, k0, k1;
    if (!f)
        return 2;
    k0 = now_s();
    while (n < 200000 && fgets(line, sizeof(line), f)) {
        char *tab = strchr(line, '\t'), *nl = strchr(line, '\n');
        if (nl)
            *nl = '\0';
        if (tab)
            *tab++ = '\0';
        if (!afv_index_keys(line, tab, &keys[n]))
            n++;
    }
    k1 = now_s();
    fclose(f);
    t0 = now_s();
    for (int r = 0; r < rounds; r++)
        for (int i = 0; i < n; i++) {
            AfvIndexFile idx;
            int rc = open_index(argv[2], &idx) ? AFV_INDEX_MISSING : afv_index_lookup(&idx, 0, &keys[i]);
            if (rc != AFV_INDEX_MISSING)
                close_index(&idx);
            if (rc >= 0 && rc <= 2)
                hits[rc] += r == 0;
            else
                bad++;
        }
    t1 = now_s();
    printf("{\"words\": %d, \"rounds\": %d, \"keys_us\": %.3f, \"lookup_us\": %.3f, \"pair\": %d, \"form\": %d, "
           "\"none\": %d, \"bad\": %d}\n",
           n, rounds, n ? (k1 - k0) * 1e6 / n : 0.0, n ? (t1 - t0) * 1e6 / ((double)n * rounds) : 0.0, hits[2], hits[1],
           hits[0], bad);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc >= 4 && !strcmp(argv[1], "build"))
        return cmd_build(argc, argv, 0);
    if (argc >= 5 && !strcmp(argv[1], "publish"))
        return cmd_build(argc, argv, 1);
    if (argc >= 4 && !strcmp(argv[1], "find"))
        return cmd_find(argc, argv);
    if (argc >= 3 && !strcmp(argv[1], "keys"))
        return cmd_keys(argc, argv);
    if (argc >= 3 && !strcmp(argv[1], "check"))
        return cmd_check(argc, argv);
    if (argc >= 3 && !strcmp(argv[1], "request"))
        return cmd_request(argv);
    if (argc >= 3 && !strcmp(argv[1], "norm"))
        return cmd_norm(argc, argv);
    if (argc >= 4 && !strcmp(argv[1], "bench"))
        return cmd_bench(argc, argv);
    fprintf(stderr, "usage: see host/afv_index_tool.c\n");
    return 2;
}
