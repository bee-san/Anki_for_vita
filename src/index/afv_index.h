/* The duplicate index (docs/duplicate-index.md): for each client app that asks
 * (ux0:data/Anki_for_vita/index/<client>.request.json), a compact, bounded file of
 * the key fields of the notes in the synced collection
 * (ux0:data/Anki_for_vita/index/<client>.idx), which the client reads offline to
 * tell whether a word is already in the user's Anki collection. The app writes it
 * after every sync that ends with the collection in step with the server; clients
 * only read it.
 *
 * What a client asks (its request.json):
 *     {"v": 1, "notetypes": ["Lapis"], "key": "Expression", "reading": "ExpressionReading"}
 * notetypes: the note types to index by name (empty or absent: every note type that
 * has the key field); key: the key field's name; reading (optional, "" or null for
 * none): the reading field's. Names are matched ignoring ASCII case.
 *
 * The keys. A note of an indexed note type gives one key, from its key field's text
 * normalised (afv_index_normalize: HTML comments, <style> and <script> elements and
 * tags removed as Anki strips them, the entities &nbsp; &amp; &lt; &gt; &quot; &apos;
 * and numeric ones decoded, sound tags removed, furigana "漢字[かんじ]" reduced to its
 * base, full-width ASCII folded, whitespace collapsed and trimmed), F:
 *  - when the request names a reading field, the note type has it and it is not
 *    empty once normalised the same way (furigana reduced to its reading, katakana
 *    folded to hiragana), R: the pair key
 *        (K_F & 0xFFFFFFFF00000000) | BE32(SHA-256(0x02 || F || 0x1F || R)[0..4])
 *  - otherwise the form key
 *        K_F = BE64(SHA-256(0x01 || F)[0..8]).
 * A pair key keeps its form key's top 32 bits, so a word's two keys are in the same
 * bucket and one read answers both. A field over AFV_INDEX_FIELD_MAX bytes gives no
 * key, nor does an empty F.
 *
 * The file (every integer little-endian):
 *     header   128 B (AFV_INDEX_H_*)
 *     dir      (2^B + 1) x u32: dir[b] = the keys in the buckets before b; dir[2^B] = N
 *     keys     N x u64, ascending; key k is in bucket k >> (64 - B) (bucket 0 when B = 0)
 * and its size is exactly 128 + 4 (2^B + 1) + 8 N. B is the least b in 0..16 with
 * keyed <= 16 << b (keyed: the notes that gave a key), so a bucket holds 16 keys on
 * average. The N keys are the distinct keys, each bucket's AFV_INDEX_MAX_BUCKET (64)
 * smallest at most (a lookup reads at most 512 B of keys), and of those the
 * AFV_INDEX_MAX_KEYS smallest; the header counts what either cap left out. The file
 * is at most AFV_INDEX_MAX_BYTES.
 *
 * A word (form, reading) is in the collection when its pair key is in the index
 * (AFV_INDEX_PAIR), or its form key is (AFV_INDEX_FORM: a note with that form and no
 * reading). A missing, damaged or other-version file, or one built for another
 * request, means "unknown": a client must treat it as "not known to be there".
 *
 * tools/afv_index.py is the reference implementation of all of it; this C code's
 * file equals its file byte for byte (tests/test_afv_index.py). */
#ifndef AFV_INDEX_H
#define AFV_INDEX_H

#include <stddef.h>
#include <stdint.h>

#define AFV_INDEX_DIR "ux0:data/Anki_for_vita/index"
#define AFV_INDEX_VERSION 1u
#define AFV_INDEX_HEADER 128u
#define AFV_INDEX_MAX_KEYS 1048576u /* 2^20 */
#define AFV_INDEX_MAX_BITS 16u
#define AFV_INDEX_LOAD 16u          /* keys per bucket, on average at most */
#define AFV_INDEX_MAX_BUCKET 64u    /* keys a bucket keeps: 512 B */
/* 128 + 4 (2^16 + 1) + 8 * 2^20 = 8,650,884 B */
#define AFV_INDEX_MAX_BYTES (AFV_INDEX_HEADER + 4u * ((1u << AFV_INDEX_MAX_BITS) + 1u) + 8u * AFV_INDEX_MAX_KEYS)
#define AFV_INDEX_FIELD_MAX 4096u   /* bytes of a field's HTML; a longer one gives no key */
#define AFV_INDEX_NAME_MAX 128u     /* bytes of a field or note type name in a request */
#define AFV_INDEX_NOTETYPES_MAX 16u /* note types a request names */
#define AFV_INDEX_REQUEST_MAX 65536u /* bytes of a request file (the interface's limit for a JSON file) */
#define AFV_INDEX_CLIENT_MAX 32u    /* a client's name: 1-32 of [a-z0-9_-] (docs/interface.md) */

/* The header: byte offsets */
#define AFV_INDEX_H_MAGIC 0        /* "AFVINDEX" */
#define AFV_INDEX_H_VERSION 8      /* u32 AFV_INDEX_VERSION */
#define AFV_INDEX_H_SIZE 12        /* u32 AFV_INDEX_HEADER */
#define AFV_INDEX_H_KEYS 16        /* u32 N */
#define AFV_INDEX_H_BITS 20        /* u32 B */
#define AFV_INDEX_H_LARGEST 24     /* u32 the largest bucket's keys, <= AFV_INDEX_MAX_BUCKET */
#define AFV_INDEX_H_FLAGS 28       /* u32 AFV_INDEX_F_* */
#define AFV_INDEX_H_SOURCE 32      /* u64 the collection's modification time (col.mod, ms since 1970; 0 unknown) */
#define AFV_INDEX_H_BUILT 40       /* u64 when it was built (ms since 1970; 0 unknown) */
#define AFV_INDEX_H_NOTES 48       /* u32 the notes read */
#define AFV_INDEX_H_KEYED 52       /* u32 the notes that gave a key (B follows from it) */
#define AFV_INDEX_H_OVER_CAP 56    /* u32 distinct keys over AFV_INDEX_MAX_KEYS, left out */
#define AFV_INDEX_H_OVER_BUCKET 60 /* u32 keys over a bucket's AFV_INDEX_MAX_BUCKET, left out */
#define AFV_INDEX_H_REQUEST 64     /* u64 the request's hash (afv_index_request_hash) */
#define AFV_INDEX_H_KEY_NAME 72    /* the key field's name as requested, UTF-8, NUL-padded, cut at a character */
#define AFV_INDEX_H_READING_NAME 96 /* the reading field's ("" = none) */
#define AFV_INDEX_H_LOST 120       /* u32 keyed notes whose key the build could not hold (0 with F_EXACT) */
#define AFV_INDEX_H_CHECK 124      /* u32 BE32(SHA-256(0x00 || bytes 0..123)[0..4]) */
#define AFV_INDEX_NAME_FIELD 24u   /* bytes of each name in the header */
/* flags */
#define AFV_INDEX_F_EXACT 1u       /* every keyed note's key was considered */

/* afv_index_lookup */
enum {
    AFV_INDEX_PAIR = 2,     /* the form and its reading: a note has both */
    AFV_INDEX_FORM = 1,     /* the form: a note has it, and no reading */
    AFV_INDEX_NONE = 0,     /* not in the index */
    AFV_INDEX_MISSING = -1, /* no index (it cannot be opened) */
    AFV_INDEX_BAD = -2,     /* damaged, another version, another request, or a read failed */
    AFV_INDEX_NOKEY = -3    /* the word gives no key (empty, or not plain text: an ASCII '[') */
};

/* ---------------- the request ---------------- */

typedef struct {
    char key[AFV_INDEX_NAME_MAX + 1], reading[AFV_INDEX_NAME_MAX + 1];
    char notetypes[AFV_INDEX_NOTETYPES_MAX][AFV_INDEX_NAME_MAX + 1];
    int n_notetypes;
} AfvIndexRequest;

/* Reads a request.json (len bytes): UTF-8 JSON, an object with "v": 1 (the number
 * 1), "key" (a string of 1-AFV_INDEX_NAME_MAX bytes), optionally "reading" (a string
 * of at most AFV_INDEX_NAME_MAX bytes, or null) and "notetypes" (an array of at most
 * AFV_INDEX_NOTETYPES_MAX such strings, none empty); no name holds a control
 * character; other keys are ignored, and a key given twice is its last value. 0, or
 * -1 for anything else (the file is not a request: no index for that client). */
int afv_index_request_parse(const char *json, size_t len, AfvIndexRequest *req);
/* The request's hash, the header's AFV_INDEX_H_REQUEST: BE64(SHA-256(0x03 ||
 * lower(key) || 0x1F || lower(reading) || for each note type in lower() and bytewise
 * ascending order, without repeats: 0x1E || lower(name))[0..8]), lower() folding
 * ASCII A-Z only. Two requests that index the same notes the same way have the same
 * hash. */
uint64_t afv_index_request_hash(const AfvIndexRequest *req);
/* A client's name as the interface allows it (1-32 of [a-z0-9_-]): 1, or 0. */
int afv_index_client_ok(const char *client);

/* ---------------- the keys ---------------- */

/* A field's HTML (n bytes at s) normalised in place, as the header comment says:
 * reading 1 for the reading field (furigana reduced to the reading, katakana as
 * hiragana). It never grows; s needs n + 1 bytes (a NUL is written after it).
 * Returns the new length. */
size_t afv_index_normalize(char *s, size_t n, int reading);

typedef struct {
    uint64_t form, pair; /* pair only with has_pair */
    int has_pair;
} AfvIndexKeys;

/* A client's word, plain UTF-8 (its dictionary form and its reading, NULL or "" for
 * none), as its key and reading fields would hold it written with HTML escaping: the
 * same normalisation, without HTML. 0 with *k, or AFV_INDEX_NOKEY when the form is
 * empty or holds an ASCII '[' (a reading that does gives no pair). */
int afv_index_keys(const char *form, const char *reading, AfvIndexKeys *k);

/* ---------------- building it (the app) ---------------- */

/* One note: its note type's ID and name, the type's field names in order, and the
 * note's fields as Anki stores notes.flds, the values joined by 0x1F. Valid until the
 * next call. The builder keeps what it found for the last few note type IDs. */
typedef struct {
    int64_t notetype_id;
    const char *notetype;
    const char *const *fields;
    int n_fields;
    const char *flds;
    size_t flds_len;
} AfvIndexNote;

/* The notes, one at a time: next returns 1 with *note, 0 after the last one, < 0 on
 * an error (the build stops with it). rewind (optional) starts again at the first
 * note: a build whose keys do not fit its memory reads the notes again, a range of
 * keys a pass. */
typedef struct {
    void *ud;
    int (*next)(void *ud, AfvIndexNote *note);
    int (*rewind)(void *ud);
} AfvIndexSource;

/* Where the file goes: write n bytes at off, 0 or < 0. */
typedef struct {
    void *ud;
    int (*write)(void *ud, uint64_t off, const void *p, size_t n);
} AfvIndexSink;

typedef struct {
    const AfvIndexRequest *request;
    uint64_t source_mod_ms; /* the collection's col.mod */
    uint64_t built_ms;      /* now */
    uint32_t max_keys;      /* 0: AFV_INDEX_MAX_KEYS (a smaller cap is for tests) */
} AfvIndexParams;

typedef struct {
    uint32_t notes, keyed;  /* notes read; notes that gave a key */
    uint32_t too_long;      /* notes left out because a field was over AFV_INDEX_FIELD_MAX */
    uint32_t keys;          /* N */
    uint32_t over_cap, over_bucket, lost; /* the header's counts */
    uint32_t bits, largest, passes;
    int exact;              /* every key considered */
    uint64_t bytes;         /* the file's size */
    size_t mem_peak;        /* of the memory given */
} AfvIndexStats;

/* The memory a build needs at least: its scratch (two fields, the output's two
 * chunks, the pass plan, the note type cache) and room for AFV_INDEX_MIN_HELD keys. */
#define AFV_INDEX_MIN_HELD 1024u
size_t afv_index_min_mem(void);
/* The memory that holds every key of `keyed` notes in one pass. */
size_t afv_index_mem_for(uint32_t keyed);

/* Builds the index of src's notes for p->request into out, the header last, in the
 * mem_size bytes at mem (8-byte aligned; nothing else is allocated). When every key
 * fits, one pass; else, with src->rewind, one pass to count and one per range of keys
 * that fits (the file is the same); without rewind, the keys that fitted (stats->exact
 * 0, the header's lost count). 0, or < 0: the source's error, a write that failed, the
 * notes changed between passes, or mem_size under afv_index_min_mem(). */
int afv_index_build(void *mem, size_t mem_size, const AfvIndexParams *p, const AfvIndexSource *src,
                    const AfvIndexSink *out, AfvIndexStats *stats);

/* ---------------- reading it (a client; tests) ---------------- */

/* A file to read: read n bytes at off, 0 or -1 (a short read is -1). */
typedef struct {
    void *ctx;
    uint64_t size;
    int (*read)(void *ctx, uint64_t off, void *dst, size_t n);
} AfvIndexFile;

/* The lookup a client makes: the header, two directory words and the word's bucket
 * (at most 512 B) read, three reads; with request_hash nonzero the header's must
 * equal it. AFV_INDEX_PAIR, _FORM or _NONE, or _BAD. A bucket is checked whole (its
 * keys in it, ascending) before it answers. No allocation; a 512-byte buffer on the
 * stack. */
int afv_index_lookup(const AfvIndexFile *f, uint64_t request_hash, const AfvIndexKeys *k);

/* What afv_index_check read from a valid file. */
typedef struct {
    uint32_t keys, bits, largest, flags, notes, keyed, over_cap, over_bucket, lost;
    uint64_t source_mod_ms, built_ms, request_hash;
    char key_name[AFV_INDEX_NAME_FIELD + 1], reading_name[AFV_INDEX_NAME_FIELD + 1];
} AfvIndexInfo;
/* Checks the whole file as a lookup would read any part of it: the header, the size,
 * the directory (from 0, ascending, ending at N, no bucket over the largest) and every
 * key (in the bucket the directory gives it, ascending). scratch (at least 64 B) is the
 * read buffer. 0 with *info, or AFV_INDEX_BAD. */
int afv_index_check(const AfvIndexFile *f, void *scratch, size_t cap, AfvIndexInfo *info);

/* ---------------- publishing it (the app) ---------------- */

/* The file system calls a publish makes (the Vita's sceIo, or POSIX on the host). */
typedef struct {
    void *ud;
    /* open path for writing (created, truncated): a handle >= 0, or < 0 */
    int (*create)(void *ud, const char *path);
    int (*write)(void *ud, int h, uint64_t off, const void *p, size_t n);
    int (*flush)(void *ud, int h);      /* the file's data on the card */
    int (*close)(void *ud, int h);
    /* open path for reading: 0 with *f (f->ctx the handle), or < 0; closed with close_read */
    int (*open_read)(void *ud, const char *path, AfvIndexFile *f);
    void (*close_read)(void *ud, AfvIndexFile *f);
    int (*exists)(void *ud, const char *path); /* 1, 0 (none), or < 0 (it cannot be told) */
    int (*remove)(void *ud, const char *path); /* 0, or < 0 */
    int (*rename)(void *ud, const char *from, const char *to); /* refuses an existing destination */
    int (*sync)(void *ud);              /* the card's directory entries (sceIoSync) */
} AfvIndexFs;

/* Builds client's index and publishes it as dir/<client>.idx the way docs/interface.md has a file
 * that replaces one written (sceIoRename refuses an existing name): first a leftover of an earlier
 * publish finished (<client>.idx and a <client>.idx.old: the .old removed) or undone (only the .old:
 * renamed back); then the new file written to <client>.idx.tmp, flushed, closed and read back whole
 * (afv_index_check, in the first 4 KiB of mem after the build); then <client>.idx renamed to
 * <client>.idx.old, the .tmp renamed to <client>.idx, the card synced, the .old removed and the card
 * synced again. A reader that finds no <client>.idx reads <client>.idx.old. A failure at any step
 * leaves a reader the old index, the new one, or (only when there was none before) none: never a file
 * that does not check. 0, or < 0. */
int afv_index_publish(const AfvIndexFs *fs, const char *dir, const char *client, void *mem, size_t mem_size,
                      const AfvIndexParams *p, const AfvIndexSource *src, AfvIndexStats *stats);

#endif
