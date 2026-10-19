/* The engine's C layer without the bridge (run under ASan and UBSan in CI): the interface's names,
 * the JSON limits, the .old rule on the host's file system (whose rename refuses an existing name,
 * as the Vita's sceIoRename does), and the inbox and outbox over a fake store. */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "account.h"
#include "errors.h"
#include "fs.h"
#include "fs_posix.h"
#include "inbox.h"
#include "jstream.h"
#include "names.h"
#include "roots.h"

static int failures, checks;
#define CHECK(c)                                                                                  \
    do {                                                                                          \
        checks++;                                                                                 \
        if (!(c)) {                                                                               \
            failures++;                                                                           \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                          \
        }                                                                                         \
    } while (0)

static unsigned char arena_mem[16u * 1024u * 1024u] __attribute__((aligned(64))); /* (the engine's 12 MiB and more) */

/* ---------------- names ---------------- */

static void test_names(void)
{
    CHECK(afv_name_client("rubi"));
    CHECK(afv_name_client("a-b_9"));
    CHECK(!afv_name_client(""));
    CHECK(!afv_name_client("Rubi"));
    CHECK(!afv_name_client("../x"));
    CHECK(!afv_name_client("abcdefghijklmnopqrstuvwxyz0123456")); /* 33 */
    CHECK(afv_name_id("3f2a9c41d0e8b7a65c4d3e2f1a0b9c8d", 32));
    CHECK(!afv_name_id("Note-1", 6));
    CHECK(!afv_name_id("a.b", 3));
    CHECK(!afv_name_id("a/b", 3));
    CHECK(!afv_name_id("", 0));
    {
        char id[65];
        memset(id, 'a', 64);
        id[64] = 0;
        CHECK(afv_name_id(id, 64));
        CHECK(!afv_name_id("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", 65));
    }
#define M(s) afv_name_media(s, sizeof(s) - 1)
    CHECK(M("shot_9f0c2e41.jpg"));
    CHECK(!M("一緒.mp3"));                     /* (only a-z 0-9 . _ -) */
    CHECK(!M("."));
    CHECK(!M(".."));
    CHECK(!M("../x.jpg"));
    CHECK(!M("a/b.jpg"));
    CHECK(!M("a\\b.jpg"));
    CHECK(!M("c:x.jpg"));
    CHECK(!M("a\nb.jpg"));
    CHECK(!M("a\x7f.jpg"));
    CHECK(!afv_name_media("a\0b.jpg", 7));     /* NUL inside */
    CHECK(!M("Shot.jpg"));                      /* capitals: rslib would store shot.jpg */
    CHECK(!M("a[1].jpg"));
    CHECK(!M("x.jpg."));
    CHECK(!M(" x.jpg"));
    CHECK(!M(".hidden.jpg"));
    CHECK(M("a-b_c.d.jpg"));
    CHECK(!M("a\xC0\xAF.jpg"));                 /* overlong '/' */
    CHECK(!M("a\xE0\x80\xAF.jpg"));             /* overlong, three bytes */
    CHECK(!M("a\xED\xA0\x80.jpg"));             /* a surrogate */
    CHECK(!M("a\xF4\x90\x80\x80.jpg"));         /* beyond U+10FFFF */
    CHECK(!M("a\xC2" ".jpg"));                     /* cut short */
    CHECK(!M("e\xCC\x81.jpg"));                 /* e + U+0301: NFD */
    CHECK(!M("\xE3\x81\x8B\xE3\x82\x99.jpg"));  /* ka + U+3099: NFD of ga */
    CHECK(!M("\xE3\x81\x8C.jpg"));              /* (not a-z 0-9 . _ -) */
    CHECK(!M("con"));
    CHECK(!M("con.txt"));
    CHECK(!M("lpt9.jpg"));
    CHECK(M("lpt10.jpg"));
    CHECK(M("console.jpg"));
    CHECK(!M("thumbs.db"));
    CHECK(!M(".ds_store"));
    CHECK(!M("a\xC2\xA0" "b.jpg"));               /* no-break space */
    CHECK(!M("\xC3\x89t\xC3\xA9.jpg"));       /* capital E acute */
    CHECK(!M("\xC3\xA9t\xC3\xA9.jpg"));
    CHECK(!M("a\xEF\xBF\xBE.jpg"));            /* U+FFFE */
    CHECK(!M("a<b>.jpg"));
    CHECK(!M("a^b.jpg"));
    CHECK(M("vitajp_0123456789abcdef0123456789abcdef.jpg"));
    CHECK(afv_name_media_why("Shot.jpg", 8) && strstr(afv_name_media_why("Shot.jpg", 8), "a-z"));
    {
        char n[122];
        memset(n, 'a', 121);
        n[121] = 0;
        CHECK(!afv_name_media(n, 121));
        CHECK(afv_name_media(n, 120));
    }
    /* note type definitions: rslib's UniCase (full case folding) and its fix_name rules */
    CHECK(afv_name_fold_eq("Word", "wORD"));
    CHECK(afv_name_fold_eq("\xC3\x84rger", "\xC3\xA4RGER"));          /* Ärger / äRGER */
    CHECK(afv_name_fold_eq("Stra\xC3\x9F" "e", "STRASSE"));               /* Straße / STRASSE (ß -> ss) */
    CHECK(afv_name_fold_eq("\xCE\xA3\xCE\xBF\xCF\x86", "\xCF\x83\xCE\xBF\xCF\x86")); /* Σοφ / σοφ */
    CHECK(afv_name_fold_eq("\xEF\xBC\xA1", "\xEF\xBD\x81"));          /* full-width A / a */
    CHECK(!afv_name_fold_eq("Word", "Words") && !afv_name_fold_eq("Front", "Back"));
    CHECK(!afv_name_fold_eq("\xE8\xAA\xAD\xE3\x81\xBF", "\xE8\xA9\xA0\xE3\x81\xBF")); /* 読み / 詠み */
    CHECK(afv_name_field_why("Expression", 10) == NULL && afv_name_field_why("Reading 2", 9) == NULL);
    CHECK(afv_name_field_why("a:b", 3) && afv_name_field_why("{x}", 3) && afv_name_field_why("q\"", 2));
    CHECK(afv_name_field_why(" lead", 5) && afv_name_field_why("trail ", 6) && afv_name_field_why("#x", 2));
    CHECK(afv_name_field_why("/x", 2) && afv_name_field_why("^x", 2) && afv_name_field_why("", 0));
    CHECK(afv_name_field_why("\xE3\x80\x80x", 4));                      /* U+3000 first */
    CHECK(afv_name_field_why("e\xCC\x81", 3));                           /* NFD */
    CHECK(afv_name_field_why("\xE8\xAA\xAD\xE3\x81\xBF", 6) == NULL); /* 読み */
    CHECK(afv_name_notetype_why("Lapis", 5) == NULL && afv_name_notetype_why("La\"pis", 6));
    /* the full NFC table (F2): a CJK compatibility ideograph, ANGSTROM SIGN, OHM SIGN, a combining
     * acute or kana voicing mark are refused; NFC text with precomposed letters is taken */
    CHECK(afv_name_notetype_why("PC\xEF\xA4\x80", 5) && afv_name_notetype_why("PA\xE2\x84\xAB", 5));
    CHECK(afv_name_field_why("\xE2\x84\xA6", 3) && afv_name_field_why("e\xCC\x81", 3) &&
          afv_name_field_why("\xE3\x81\x8B\xE3\x82\x99", 6));
    CHECK(!afv_name_field_why("caf\xC3\xA9", 5) && !afv_name_field_why("\xE3\x81\x8C\xE3\x81\xA3\xE3\x81\x93\xE3\x81\x86", 12));
    CHECK(afv_name_nfc_suspect("\xE5\xAD\xA6\xE6\xA0\xA1", 6) == 0); /* 学校 */
    CHECK(afv_name_notetype_file("lapis-1.7.0.json", 16));
    CHECK(!afv_name_notetype_file("lapis.txt", 9));
    CHECK(!afv_name_notetype_file("../a.json", 9));
}

/* ---------------- JSON limits ---------------- */

static void test_json(void)
{
    char deep[200], str[64];
    AfvJp p;
    int depth_ok = 1, t;
    /* 64 levels parse; the 65th is refused */
    memset(deep, '[', 64);
    memset(deep + 64, ']', 64);
    afv_jp_init_mem(&p, deep, 128, str, sizeof(str));
    while ((t = afv_jp_next(&p)) != AFV_JP_EOF)
        if (t == AFV_JP_ERROR) {
            depth_ok = 0;
            break;
        }
    CHECK(depth_ok);
    memset(deep, '[', 65);
    memset(deep + 65, ']', 65);
    afv_jp_init_mem(&p, deep, 130, str, sizeof(str));
    while ((t = afv_jp_next(&p)) != AFV_JP_EOF && t != AFV_JP_ERROR)
        ;
    CHECK(t == AFV_JP_ERROR && p.err == AFV_E_TOO_LARGE);
    /* a string longer than its buffer is read through and flagged, never stored whole */
    {
        char s[300];
        memset(s, 'x', sizeof(s));
        s[0] = '"';
        s[299] = '"';
        afv_jp_init_mem(&p, s, 300, str, sizeof(str));
        CHECK(afv_jp_next(&p) == AFV_JP_STR && p.trunc && p.str_len == sizeof(str) - 1);
    }
    /* malformed: trailing comma, unterminated string, a control character, garbage after */
    {
        const char *bad[] = {"[1,]", "{\"a\":1,}", "\"abc", "\"a\x01\"", "{} x", "{\"a\" 1}", "01", "-"};
        for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
            int saw_err = 0;
            afv_jp_init_mem(&p, bad[i], strlen(bad[i]), str, sizeof(str));
            for (int k = 0; k < 20; k++) {
                t = afv_jp_next(&p);
                if (t == AFV_JP_ERROR) {
                    saw_err = 1;
                    break;
                }
                if (t == AFV_JP_EOF)
                    break;
            }
            CHECK(saw_err);
        }
    }
    /* escapes: a surrogate pair decodes; a lone surrogate is malformed (docs/interface.md) */
    {
        const char *pair = "\"\\ud83d\\ude00x\"";
        const char *lone[] = {"\"\\ud800x\"", "\"\\ud800\"", "\"\\udc00\"", "\"\\ud800\\u0041\"", "\"\\ud800\\n\""};
        afv_jp_init_mem(&p, pair, strlen(pair), str, sizeof(str));
        CHECK(afv_jp_next(&p) == AFV_JP_STR && !strcmp(p.str, "\xF0\x9F\x98\x80x"));
        for (size_t i = 0; i < sizeof(lone) / sizeof(lone[0]); i++) {
            afv_jp_init_mem(&p, lone[i], strlen(lone[i]), str, sizeof(str));
            CHECK(afv_jp_next(&p) == AFV_JP_ERROR);
        }
    }
}

/* ---------------- the .old rule ---------------- */

static char tmpdir[256];

static void rm_rf(const char *p)
{
    char cmd[600];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", p);
    if (system(cmd)) {
    }
}

static int exists(const char *p)
{
    struct stat st;
    return !stat(p, &st);
}

static void put(const char *p, const char *s)
{
    FILE *f = fopen(p, "wb");
    fputs(s, f);
    fclose(f);
}

static AfvFs base_fs;

/* a file system that cannot remove a .old (another program holds it open) */
static int remove_but_old(void *ud, const char *path)
{
    size_t n = strlen(path);
    if (n > 4 && !strcmp(path + n - 4, ".old"))
        return AFV_E_SYNC_LOCAL;
    return base_fs.remove(ud, path);
}

static void test_old_rule(void)
{
    AfvFs fs;
    AfvArena a;
    char p[512], q[600], *data;
    size_t len;
    afv_fs_posix(&fs);
    afv_arena_init(&a, arena_mem, sizeof(arena_mem));
    snprintf(p, sizeof(p), "%s/status.json", tmpdir);
    /* the host's rename refuses an existing name, as the Vita's does */
    put(p, "x");
    snprintf(q, sizeof(q), "%s/other", tmpdir);
    put(q, "y");
    CHECK(fs.rename(fs.ud, q, p) < 0);
    remove(q);
    remove(p);
    CHECK(afv_fs_write_new(&fs, p, "one", 3) == 0);
    CHECK(afv_fs_replace(&fs, p, "two", 3) == 0);
    CHECK(afv_fs_read(&fs, &a, p, 100, 1, &data, &len) == 0 && len == 3 && !memcmp(data, "two", 3));
    snprintf(q, sizeof(q), "%s.old", p);
    CHECK(!exists(q));
    snprintf(q, sizeof(q), "%s.tmp", p);
    CHECK(!exists(q));
    /* a writer stopped between steps 2 and 3: only <name>.old; a reader reads it */
    snprintf(q, sizeof(q), "%s.old", p);
    CHECK(rename(p, q) == 0);
    CHECK(!exists(p));
    CHECK(afv_fs_read(&fs, &a, p, 100, 1, &data, &len) == 0 && len == 3 && !memcmp(data, "two", 3));
    CHECK(afv_fs_read(&fs, &a, p, 100, 0, &data, &len) == AFV_FS_ABSENT);
    /* the next writer puts it back first, then replaces it */
    CHECK(afv_fs_replace(&fs, p, "three", 5) == 0);
    CHECK(afv_fs_read(&fs, &a, p, 100, 0, &data, &len) == 0 && len == 5 && !memcmp(data, "three", 5));
    CHECK(!exists(q));
    /* a leftover .tmp is replaced; too large is refused */
    snprintf(q, sizeof(q), "%s.tmp", p);
    put(q, "junk");
    CHECK(afv_fs_replace(&fs, p, "four", 4) == 0 && !exists(q));
    CHECK(afv_fs_read(&fs, &a, p, 3, 0, &data, &len) == AFV_E_TOO_LARGE);
    /* step 4's removal of the .old fails: the write still stands, the .old stays for the next one */
    {
        AfvFs ff = fs;
        base_fs = fs;
        ff.remove = remove_but_old;
        snprintf(q, sizeof(q), "%s.old", p);
        CHECK(afv_fs_replace(&ff, p, "five", 4) == 0 && exists(q));
        CHECK(afv_fs_read(&fs, &a, p, 100, 0, &data, &len) == 0 && len == 4 && !memcmp(data, "five", 4));
        CHECK(afv_fs_replace(&fs, p, "six", 3) == 0 && !exists(q));
    }
    /* remove_all takes every copy */
    snprintf(q, sizeof(q), "%s.old", p);
    put(q, "old");
    CHECK(afv_fs_remove_all(&fs, p) == 0 && !exists(p) && !exists(q));
}

/* ---------------- the inbox over a fake store ---------------- */

typedef struct {
    int64_t nid, ntid;
    char guid[40], flds[512];
} FakeNote;

typedef struct {
    AfvNotetype nts[4];
    char nt_names[4][32];
    int n_nts;
    FakeNote notes[64];
    int n_notes;
    char media[16][64];
    char media_bytes[16][64];
    int n_media;
    int adds;
} Fake;

static int f_nt_find(void *ud, int64_t id, const char *name, AfvNotetype *out)
{
    Fake *f = (Fake *)ud;
    for (int i = 0; i < f->n_nts; i++)
        if ((id && f->nts[i].id == id) || (!id && name && !strcmp(f->nt_names[i], name))) {
            *out = f->nts[i];
            /* (the names point into out's own buffer) */
            for (int k = 0; k < out->n_fields; k++)
                out->field[k] = out->names + (f->nts[i].field[k] - f->nts[i].names);
            return 0;
        }
    return AFV_STORE_NONE;
}

static void fake_nt(Fake *f, int64_t id, const char *name, const char *const *fields, int n)
{
    AfvNotetype *nt = &f->nts[f->n_nts];
    size_t at = 0;
    memset(nt, 0, sizeof(*nt));
    nt->id = id;
    for (int i = 0; i < n; i++) {
        memcpy(nt->names + at, fields[i], strlen(fields[i]) + 1);
        nt->field[i] = nt->names + at;
        at += strlen(fields[i]) + 1;
    }
    nt->n_fields = n;
    snprintf(f->nt_names[f->n_nts], sizeof(f->nt_names[0]), "%s", name);
    f->n_nts++;
}

static int f_nt_add(void *ud, const char *json, size_t len, AfvNotetype *out)
{
    Fake *f = (Fake *)ud;
    static const char *const fields[] = {"Word", "Reading", "Picture"};
    if (!strstr(json, "\"Word\""))
        return AFV_E_PARSE; /* (what rslib would refuse) */
    (void)len;
    fake_nt(f, 7000, "Mining", fields, 3);
    return f_nt_find(ud, 7000, NULL, out);
}

static int f_foreach(void *ud, int64_t ntid, int (*fn)(void *ctx, int64_t nid, const char *guid, const char *flds, size_t len),
                     void *ctx)
{
    Fake *f = (Fake *)ud;
    for (int i = 0; i < f->n_notes; i++)
        if ((!ntid || f->notes[i].ntid == ntid) && fn(ctx, f->notes[i].nid, f->notes[i].guid, f->notes[i].flds,
                                            strlen(f->notes[i].flds)) < 0)
            return AFV_E_CANCELLED;
    return 0;
}

static int f_add_note(void *ud, const AfvStoreNote *n, int64_t *nid, int *existed)
{
    Fake *f = (Fake *)ud;
    FakeNote *x;
    size_t at = 0;
    if (n->deck && !strcmp(n->deck, "Filtered"))
        return AFV_E_PARSE; /* (rslib refuses a note for a filtered deck: the bridge's RSL_E_ARG) */
    for (int i = 0; i < f->n_notes; i++)
        if (!strcmp(f->notes[i].guid, n->guid)) {
            *nid = f->notes[i].nid;
            *existed = 1;
            return 0;
        }
    x = &f->notes[f->n_notes++];
    memset(x, 0, sizeof(*x));
    x->nid = n->created * 1000 + f->n_notes;
    x->ntid = n->notetype_id;
    snprintf(x->guid, sizeof(x->guid), "%s", n->guid);
    for (int i = 0; i < n->n_fields; i++) {
        if (i)
            x->flds[at++] = 0x1F;
        at += (size_t)snprintf(x->flds + at, sizeof(x->flds) - at, "%s", n->fields[i]);
    }
    *nid = x->nid;
    *existed = 0;
    f->adds++;
    return 0;
}

static int f_media_status(void *ud, const char *name, const void *data, size_t len, int *status)
{
    Fake *f = (Fake *)ud;
    *status = AFV_MEDIA_ABSENT;
    for (int i = 0; i < f->n_media; i++)
        if (!strcmp(f->media[i], name))
            *status = strlen(f->media_bytes[i]) == len && !memcmp(f->media_bytes[i], data, len) ? AFV_MEDIA_SAME
                                                                                                   : AFV_MEDIA_DIFFERENT;
    return 0;
}

static int f_remove_media(void *ud, const char *name)
{
    Fake *f = (Fake *)ud;
    for (int i = 0; i < f->n_media; i++)
        if (!strcmp(f->media[i], name)) {
            f->n_media--;
            memmove(f->media[i], f->media[i + 1], sizeof(f->media[0]) * (size_t)(f->n_media - i));
            memmove(f->media_bytes[i], f->media_bytes[i + 1], sizeof(f->media_bytes[0]) * (size_t)(f->n_media - i));
            return 0;
        }
    return 0;
}

static int f_add_media(void *ud, const char *name, const void *data, size_t len)
{
    Fake *f = (Fake *)ud;
    snprintf(f->media[f->n_media], 64, "%s", name);
    snprintf(f->media_bytes[f->n_media], 64, "%.*s", (int)len, (const char *)data);
    f->n_media++;
    return 0;
}

static char root[300];

static void note_file(const char *client, const char *id, const char *body)
{
    char p[600];
    snprintf(p, sizeof(p), "%s/inbox", root);
    mkdir(p, 0755);
    snprintf(p, sizeof(p), "%s/inbox/%s", root, client);
    mkdir(p, 0755);
    snprintf(p, sizeof(p), "%s/inbox/%s/%s.json", root, client, id);
    put(p, body);
}

static void client_file(const char *client, const char *sub, const char *name, const char *body)
{
    char p[600];
    snprintf(p, sizeof(p), "%s/inbox/%s/%s", root, client, sub);
    mkdir(p, 0755);
    snprintf(p, sizeof(p), "%s/inbox/%s/%s/%s", root, client, sub, name);
    put(p, body);
}

static int result_is(const char *client, const char *id, const char *status, int synced)
{
    char p[600], buf[700];
    FILE *f;
    size_t n;
    snprintf(p, sizeof(p), "%s/outbox/%s/%s.json", root, client, id);
    if (!(f = fopen(p, "rb")))
        return 0;
    n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = 0;
    {
        char want[80];
        snprintf(want, sizeof(want), "\"status\":\"%s\",\"synced\":%s", status, synced ? "true" : "false");
        return strstr(buf, want) != NULL;
    }
}

static int inbox_has(const char *client, const char *rel)
{
    char p[600];
    snprintf(p, sizeof(p), "%s/inbox/%s/%s", root, client, rel);
    return exists(p);
}

static void test_inbox(void)
{
    static const char *const basic[] = {"Front", "Back"};
    static const char *const lapis[] = {"Expression", "ExpressionReading", "Picture"};
    static Fake f;
    AfvStore st = {&f, f_nt_find, f_nt_add, f_foreach, f_add_note, f_media_status, f_add_media, f_remove_media, NULL};
    AfvFs fs;
    AfvArena a;
    AfvInboxEnv env;
    AfvInboxCounts k;
    char guid[16];
    memset(&f, 0, sizeof(f));
    fake_nt(&f, 1001, "Basic", basic, 2);
    fake_nt(&f, 1667218449922LL, "Lapis", lapis, 3);
    /* the collection's own note: 一緒 / いっしょ (the duplicate check's target) */
    f.notes[0].nid = 42;
    f.notes[0].ntid = 1667218449922LL;
    snprintf(f.notes[0].guid, sizeof(f.notes[0].guid), "desk-guid");
    snprintf(f.notes[0].flds, sizeof(f.notes[0].flds), "<b>一緒</b>\x1fイッショ\x1f");
    f.n_notes = 1;
    snprintf(f.media[0], 64, "taken.jpg");
    snprintf(f.media_bytes[0], 64, "OTHER");
    f.n_media = 1;
    afv_fs_posix(&fs);
    afv_arena_init(&a, arena_mem, sizeof(arena_mem));
    snprintf(root, sizeof(root), "%s/root", tmpdir);
    mkdir(root, 0755);
    memset(&env, 0, sizeof(env));
    env.fs = &fs;
    env.store = &st;
    env.root = root;
    env.now = 1792400000;

    /* the interface's example GUID */
    afv_inbox_derive_guid("example", "note-1", guid);
    CHECK(!strcmp(guid, "oF4?,+sN%`"));

    note_file("rubi", "a1", "{\"v\":1,\"id\":\"a1\",\"notetype\":{\"name\":\"Basic\"},\"deck\":\"Default\","
                            "\"fields\":{\"Front\":\"犬\",\"Back\":\"dog\"},\"created\":1792399207}");
    note_file("rubi", "a2", "{\"v\":1,\"id\":\"a2\",\"notetype\":{\"id\":1667218449922,\"name\":\"Lapis\"},"
                            "\"deck\":\"Mining\",\"fields\":{\"Expression\":\"一緒\",\"ExpressionReading\":\"いっしょ\"},"
                            "\"created\":1792399208,\"duplicate_check\":{\"fields\":[\"Expression\",\"ExpressionReading\"]}}");
    note_file("rubi", "a3", "{\"v\":1,\"id\":\"a3\",\"notetype\":{\"name\":\"Basic\"},\"deck\":\"Default\","
                            "\"fields\":{\"Front\":\"x\",\"Nope\":\"y\"},\"created\":1792399209}");
    note_file("rubi", "a4", "{\"v\":1,\"id\":\"a4\",\"notetype\":{\"name\":\"Mining\",\"definition\":\"mining.json\"},"
                            "\"deck\":\"Mining\",\"fields\":{\"Word\":\"猫\",\"Picture\":\"<img src=\\\"p1.jpg\\\">\"},"
                            "\"media\":[\"p1.jpg\"],\"created\":1792399210}");
    client_file("rubi", "notetypes", "mining.json",
                "{\"name\":\"Mining\",\"flds\":[{\"name\":\"Word\"},{\"name\":\"Reading\"},{\"name\":\"Picture\"}],"
                "\"tmpls\":[{\"name\":\"Card 1\",\"qfmt\":\"{{Word}}\",\"afmt\":\"{{Reading}}\"}]}");
    /* definitions the app refuses before rslib sees them: no templates, a field twice, 65 fields */
    client_file("rubi", "notetypes", "notmpl.json", "{\"name\":\"N1\",\"flds\":[{\"name\":\"A\"}],\"tmpls\":[]}");
    client_file("rubi", "notetypes", "twice.json",
                "{\"name\":\"N2\",\"flds\":[{\"name\":\"A\"},{\"name\":\"A\"}],\"tmpls\":[{}]}");
    {
        char big[4096];
        size_t at = (size_t)snprintf(big, sizeof(big), "{\"name\":\"N3\",\"tmpls\":[{}],\"flds\":[");
        for (int i = 0; i < 65; i++)
            at += (size_t)snprintf(big + at, sizeof(big) - at, "%s{\"name\":\"f%d\"}", i ? "," : "", i);
        snprintf(big + at, sizeof(big) - at, "]}");
        client_file("rubi", "notetypes", "many.json", big);
    }
    note_file("rubi", "d1", "{\"v\":1,\"id\":\"d1\",\"notetype\":{\"name\":\"N1\",\"definition\":\"notmpl.json\"},"
                            "\"deck\":\"D\",\"fields\":{\"A\":\"x\"},\"created\":1792399220}");
    note_file("rubi", "d2", "{\"v\":1,\"id\":\"d2\",\"notetype\":{\"name\":\"N2\",\"definition\":\"twice.json\"},"
                            "\"deck\":\"D\",\"fields\":{\"A\":\"x\"},\"created\":1792399221}");
    note_file("rubi", "d3", "{\"v\":1,\"id\":\"d3\",\"notetype\":{\"name\":\"N3\",\"definition\":\"many.json\"},"
                            "\"deck\":\"D\",\"fields\":{\"f0\":\"x\"},\"created\":1792399222}");
    /* definitions: the name must be the note's, the id too when the note gives one; field names
     * unique ignoring letter case */
    client_file("rubi", "notetypes", "other.json",
                "{\"name\":\"Other\",\"flds\":[{\"name\":\"A\"}],\"tmpls\":[{}]}");
    client_file("rubi", "notetypes", "case.json",
                "{\"name\":\"Case\",\"flds\":[{\"name\":\"Word\"},{\"name\":\"word\"}],\"tmpls\":[{}]}");
    client_file("rubi", "notetypes", "fold.json",
                "{\"name\":\"Fold\",\"flds\":[{\"name\":\"Stra\xC3\x9F" "e\"},{\"name\":\"STRASSE\"}],\"tmpls\":[{}]}");
    note_file("rubi", "e4", "{\"v\":1,\"id\":\"e4\",\"notetype\":{\"name\":\"Fold\",\"definition\":\"fold.json\"},"
                            "\"deck\":\"D\",\"fields\":{\"STRASSE\":\"x\"},\"created\":1792399234}");
    client_file("rubi", "notetypes", "colon.json",
                "{\"name\":\"Colon\",\"flds\":[{\"name\":\"a:b\"}],\"tmpls\":[{}]}");
    note_file("rubi", "e5", "{\"v\":1,\"id\":\"e5\",\"notetype\":{\"name\":\"Colon\",\"definition\":\"colon.json\"},"
                            "\"deck\":\"D\",\"fields\":{\"a:b\":\"x\"},\"created\":1792399235}");
    client_file("rubi", "notetypes", "withid.json",
                "{\"name\":\"WithId\",\"id\":5,\"flds\":[{\"name\":\"A\"}],\"tmpls\":[{}]}");
    note_file("rubi", "e1", "{\"v\":1,\"id\":\"e1\",\"notetype\":{\"name\":\"Mine\",\"definition\":\"other.json\"},"
                            "\"deck\":\"D\",\"fields\":{\"A\":\"x\"},\"created\":1792399230}");
    note_file("rubi", "e2", "{\"v\":1,\"id\":\"e2\",\"notetype\":{\"name\":\"Case\",\"definition\":\"case.json\"},"
                            "\"deck\":\"D\",\"fields\":{\"Word\":\"x\"},\"created\":1792399231}");
    note_file("rubi", "e3", "{\"v\":1,\"id\":\"e3\",\"notetype\":{\"name\":\"WithId\",\"id\":6,\"definition\":\"withid.json\"},"
                            "\"deck\":\"D\",\"fields\":{\"A\":\"x\"},\"created\":1792399232}");
    /* Anki refuses a note for a filtered deck: that note only */
    note_file("rubi", "f1", "{\"v\":1,\"id\":\"f1\",\"notetype\":{\"name\":\"Basic\"},\"deck\":\"Filtered\","
                            "\"fields\":{\"Front\":\"f\"},\"created\":1792399233}");
    /* nested over 64 levels: malformed whatever its v */
    {
        char deep[400];
        size_t at = (size_t)snprintf(deep, sizeof(deep), "{\"v\":2,\"x\":");
        for (int i = 0; i < 70; i++)
            deep[at++] = '[';
        for (int i = 0; i < 70; i++)
            deep[at++] = ']';
        deep[at++] = '}';
        deep[at] = 0;
        note_file("rubi", "g1", deep);
    }
    /* a later version of the interface: left in place, whatever its shape */
    note_file("rubi", "v2", "{\"v\":2,\"id\":\"v2\",\"whatever\":[1,2,3]}");
    note_file("rubi", "t1", "{\"v\":1,\"id\":\"t1\",\"notetype\":{\"name\":\"Basic\"},\"deck\":\"Default\","
                            "\"fields\":{\"Front\":\"a\"},\"tags\":[\"a\\u3000b\"],\"created\":1792399223}");
    note_file("rubi", "t2", "{\"v\":1,\"id\":\"t2\",\"notetype\":{\"name\":\"Basic\",\"name\":\"Basic\"},\"deck\":\"Default\","
                            "\"fields\":{\"Front\":\"a\"},\"created\":1792399224}");
    note_file("rubi", "t5", "{\"v\":1,\"id\":\"t5\",\"notetype\":{\"name\":\"Basic\"},\"deck\":\"Default\","
                            "\"fields\":{\"Front\":\"a\"},\"tags\":[\"x\\u00a0y\"],\"created\":1792399226}");
    note_file("rubi", "t6", "{\"v\":1,\"id\":\"t6\",\"notetype\":{\"name\":\"Basic\"},\"deck\":\"Default\","
                            "\"fields\":{\"Front\":\"a\"},\"tags\":[\"a b\"],\"created\":1792399227}");
    /* F6: a later version's file that holds a key twice (or a NUL) is malformed, not left in place */
    note_file("rubi", "v3", "{\"v\":2,\"id\":\"v3\",\"id\":\"v3\"}");
    note_file("rubi", "t3", "{\"v\":1,\"id\":\"t3\",\"notetype\":{\"name\":\"Basic\"},\"deck\":\"Default\","
                            "\"fields\":{\"Front\":\"a\"},\"created\":1000000000}");
    note_file("rubi", "t4", "{\"v\":1,\"id\":\"t4\",\"notetype\":{\"name\":\"Basic\"},\"deck\":\"Default\","
                            "\"fields\":{\"Front\":\"a\"},\"duplicate_check\":{\"fields\":[]},\"created\":1792399225}");
    client_file("rubi", "media", "p1.jpg", "JPEGBYTES");
    note_file("rubi", "a5", "{\"v\":1,\"id\":\"a5\",\"notetype\":{\"name\":\"Basic\"},\"deck\":\"Default\","
                            "\"fields\":{\"Front\":\"y\"},\"media\":[\"../evil.jpg\"],\"created\":1792399211}");
    note_file("rubi", "a6", "{\"v\":1,\"id\":\"a6\",\"notetype\":{\"name\":\"Basic\"},\"deck\":\"Default\","
                            "\"fields\":{\"Front\":\"z\"},\"media\":[\"taken.jpg\"],\"created\":1792399212}");
    client_file("rubi", "media", "taken.jpg", "MINE");
    note_file("rubi", "a7", "{\"v\":1,\"id\":\"wrong\",\"notetype\":{\"name\":\"Basic\"},\"deck\":\"D\","
                            "\"fields\":{},\"created\":1}");
    note_file("rubi", "a8", "not json");
    note_file("rubi", "Upper", "{\"v\":1}");
    note_file("rubi", "a9", "{\"v\":1,\"id\":\"a9\",\"notetype\":{\"name\":\"NoSuch\"},\"deck\":\"D\","
                            "\"fields\":{},\"created\":1}");
    note_file("other", "b1", "{\"v\":1,\"id\":\"b1\",\"guid\":\"SAMEGUID\",\"notetype\":{\"name\":\"Basic\"},"
                             "\"deck\":\"Default\",\"fields\":{\"Front\":\"q\"},\"created\":1792399213}");
    note_file("Other", "b2", "{}"); /* a client name breaking the rules: left alone */
    note_file("rubi", "n1", "{\"v\":1,\"id\":\"n1\",\"notetype\":{\"name\":\"Basic\"},\"deck\":\"Default\","
                            "\"fields\":{\"Front\":\"a\\u0000b\"},\"created\":1792399215}");
    note_file("rubi", "n2", "{\"v\":1,\"id\":\"n2\\u0000x\",\"notetype\":{\"name\":\"Basic\"},\"deck\":\"Default\","
                            "\"fields\":{\"Front\":\"a\"},\"created\":1792399216}");
    note_file("rubi", "n3", "{\"v\":1,\"id\":\"n3\",\"notetype\":{\"name\":\"Basic\"},\"deck\":\"Default\","
                            "\"fields\":{\"Front\":\"a\"},\"tags\":[\"x\\u0000y\"],\"created\":1792399217}");
    {
        /* a file over 64 KiB */
        char p[600];
        FILE *fh;
        snprintf(p, sizeof(p), "%s/inbox/rubi/big.json", root);
        fh = fopen(p, "wb");
        for (int i = 0; i < 70000; i++)
            fputc(' ', fh);
        fclose(fh);
    }
    CHECK(afv_inbox_add(&env, &a, &k) == 0);
    CHECK(k.added == 3 && k.duplicate == 1 && k.inserted == 3);
    CHECK(result_is("rubi", "n1", "rejected", 0) && result_is("rubi", "n2", "rejected", 0) && result_is("rubi", "n3", "rejected", 0));
    {
        char pth[600], buf[700];
        FILE *fh;
        size_t n;
        snprintf(pth, sizeof(pth), "%s/outbox/rubi/n1.json", root);
        fh = fopen(pth, "rb");
        n = fh ? fread(buf, 1, sizeof(buf) - 1, fh) : 0;
        if (fh)
            fclose(fh);
        buf[n] = 0;
        CHECK(strstr(buf, "NUL character") != NULL);
        snprintf(pth, sizeof(pth), "%s/outbox/rubi/a5.json", root);
        fh = fopen(pth, "rb");
        n = fh ? fread(buf, 1, sizeof(buf) - 1, fh) : 0;
        if (fh)
            fclose(fh);
        buf[n] = 0;
        CHECK(strstr(buf, "media file name") != NULL && !strstr(buf, "evil")); /* the rule, never the name */
    }
    CHECK(result_is("rubi", "a1", "added", 0));
    CHECK(result_is("rubi", "a2", "duplicate", 0));
    CHECK(result_is("rubi", "a3", "rejected", 0));
    CHECK(result_is("rubi", "a4", "added", 0));
    CHECK(result_is("rubi", "a5", "rejected", 0));
    CHECK(result_is("rubi", "a6", "rejected", 0));
    CHECK(result_is("rubi", "a7", "rejected", 0));
    CHECK(result_is("rubi", "a8", "rejected", 0));
    CHECK(result_is("rubi", "a9", "rejected", 0));
    CHECK(result_is("rubi", "big", "rejected", 0));
    CHECK(result_is("other", "b1", "added", 0));
    CHECK(!result_is("rubi", "Upper", "rejected", 0));
    CHECK(f.n_media == 2 && !strcmp(f.media[1], "p1.jpg") && !strcmp(f.media_bytes[1], "JPEGBYTES"));
    /* final results leave the inbox; the rest stay until the server has them */
    CHECK(inbox_has("rubi", "a1.json") && inbox_has("rubi", "a4.json") && inbox_has("rubi", "media/p1.jpg"));
    CHECK(!inbox_has("rubi", "a2.json") && !inbox_has("rubi", "a3.json") && !inbox_has("rubi", "a6.json"));
    CHECK(inbox_has("rubi", "Upper.json"));
    CHECK(inbox_has("rubi", "media/taken.jpg")); /* (the client's: the app never removes inbox media) */
    CHECK(result_is("rubi", "d1", "rejected", 0) && result_is("rubi", "d2", "rejected", 0) && result_is("rubi", "d3", "rejected", 0));
    CHECK(f.n_nts == 3); /* (only Mining was added: no stray note type) */
    CHECK(result_is("rubi", "e1", "rejected", 0) && result_is("rubi", "e2", "rejected", 0) && result_is("rubi", "e3", "rejected", 0));
    CHECK(result_is("rubi", "e4", "rejected", 0) && result_is("rubi", "e5", "rejected", 0));
    CHECK(result_is("rubi", "f1", "rejected", 0) && result_is("rubi", "g1", "rejected", 0));
    CHECK(!result_is("rubi", "v2", "rejected", 0) && !result_is("rubi", "v2", "added", 0) && inbox_has("rubi", "v2.json"));
    CHECK(result_is("rubi", "t5", "rejected", 0) && result_is("rubi", "t6", "rejected", 0) && result_is("rubi", "v3", "rejected", 0));
    CHECK(result_is("rubi", "t1", "rejected", 0) && result_is("rubi", "t2", "rejected", 0) &&
          result_is("rubi", "t3", "rejected", 0) && result_is("rubi", "t4", "rejected", 0));
    /* a second run before any sync: the same notes, the store says they exist: still "added" */
    f.adds = 0;
    CHECK(afv_inbox_add(&env, &a, &k) == 0);
    CHECK(f.adds == 0 && k.added == 3 && k.exists == 0 && k.inserted == 0);
    CHECK(result_is("rubi", "a1", "added", 0));
    /* the sync went through: final, synced, files removed */
    CHECK(afv_inbox_finalize(&env, &a, &k) == 0);
    CHECK(k.final_now == 3 && k.pending == 0);
    CHECK(result_is("rubi", "a1", "added", 1) && result_is("rubi", "a4", "added", 1) && result_is("other", "b1", "added", 1));
    CHECK(!inbox_has("rubi", "a1.json") && !inbox_has("rubi", "a4.json") && inbox_has("rubi", "media/p1.jpg"));
    /* a client hands the same GUID in again under a new id: exists (the GUID decides) */
    note_file("other", "b3", "{\"v\":1,\"id\":\"b3\",\"guid\":\"SAMEGUID\",\"notetype\":{\"name\":\"Basic\"},"
                             "\"deck\":\"Default\",\"fields\":{\"Front\":\"q\"},\"created\":1792399214}");
    CHECK(afv_inbox_add(&env, &a, &k) == 0 && k.exists == 1 && result_is("other", "b3", "exists", 0));
    {
        int pending = -1;
        {
            int unknown = -1;
            CHECK(afv_inbox_pending(&env, &a, &pending, &unknown) == 0 && pending == 1 && unknown == 1);
        }
    }
    /* a run that stopped between its adds and their records left its journal: j1 was added by it
     * (its note id is created * 1000), j2's GUID is a desktop note's: added, exists */
    {
        char p[600];
        snprintf(p, sizeof(p), "%s/private/inbox/rubi", root);
        mkdir(p, 0755);
        snprintf(p, sizeof(p), "%s/private/inbox/rubi/.adding.json", root);
        put(p, "{\"v\":1,\"time_ms\":1792400000000,\"ids\":[\"j1\",\"j2\",\"j3\"]}");
        /* j3: added by that run, stopped before the bridge retimed it: the add's own time as its id */
        f.notes[f.n_notes].nid = 1792400000500LL;
        f.notes[f.n_notes].ntid = 1001;
        snprintf(f.notes[f.n_notes].guid, sizeof(f.notes[0].guid), "GUID-J3");
        f.n_notes++;
        note_file("rubi", "j3", "{\"v\":1,\"id\":\"j3\",\"guid\":\"GUID-J3\",\"notetype\":{\"name\":\"Basic\"},"
                                "\"deck\":\"Default\",\"fields\":{\"Front\":\"l\"},\"created\":1792399302}");
        f.notes[f.n_notes].nid = 1792399300000LL;
        f.notes[f.n_notes].ntid = 1001;
        snprintf(f.notes[f.n_notes].guid, sizeof(f.notes[0].guid), "GUID-J1");
        f.n_notes++;
        f.notes[f.n_notes].nid = 1600000000123LL;
        f.notes[f.n_notes].ntid = 1001;
        snprintf(f.notes[f.n_notes].guid, sizeof(f.notes[0].guid), "GUID-J2");
        f.n_notes++;
        note_file("rubi", "j1", "{\"v\":1,\"id\":\"j1\",\"guid\":\"GUID-J1\",\"notetype\":{\"name\":\"Basic\"},"
                                "\"deck\":\"Default\",\"fields\":{\"Front\":\"j\"},\"created\":1792399300}");
        note_file("rubi", "j2", "{\"v\":1,\"id\":\"j2\",\"guid\":\"GUID-J2\",\"notetype\":{\"name\":\"Basic\"},"
                                "\"deck\":\"Default\",\"fields\":{\"Front\":\"k\"},\"created\":1792399301}");
        CHECK(afv_inbox_add(&env, &a, &k) == 0);
        CHECK(result_is("rubi", "j1", "added", 0) && result_is("rubi", "j2", "exists", 0) && result_is("rubi", "j3", "added", 0));
        CHECK(!exists(p)); /* (the journal goes once the records are written) */
        /* the client removes an outbox report early: the app's own record still decides */
        snprintf(p, sizeof(p), "%s/outbox/rubi/j1.json", root);
        remove(p);
        CHECK(afv_inbox_finalize(&env, &a, &k) == 0 && result_is("rubi", "j1", "added", 1) && !inbox_has("rubi", "j1.json"));
    }
    /* F5: a file where outbox/<client>/ goes (any app can make one) stops only that client's reports,
     * never the sync: the notes are added, their records written, their inbox files kept until the
     * reports can be written; then the next sync writes them */
    {
        char p[600];
        snprintf(p, sizeof(p), "%s/outbox/evil", root);
        put(p, "not a folder");
        note_file("evil", "e1", "{\"v\":1,\"id\":\"e1\",\"notetype\":{\"name\":\"Basic\"},\"deck\":\"Default\","
                                "\"fields\":{\"Front\":\"evil\"},\"created\":1792399700}");
        note_file("evil", "e2", "{\"v\":1,\"id\":\"e2\",\"notetype\":{\"name\":\"NoSuch\"},\"deck\":\"Default\","
                                "\"fields\":{\"Front\":\"x\"},\"created\":1792399701}");
        note_file("good", "g1", "{\"v\":1,\"id\":\"g1\",\"notetype\":{\"name\":\"Basic\"},\"deck\":\"Default\","
                                "\"fields\":{\"Front\":\"good\"},\"created\":1792399702}");
        CHECK(afv_inbox_add(&env, &a, &k) == 0 && result_is("good", "g1", "added", 0));
        CHECK(inbox_has("evil", "e1.json") && inbox_has("evil", "e2.json")); /* (kept: their reports are not written) */
        remove(p);
        CHECK(afv_inbox_add(&env, &a, &k) == 0 && result_is("evil", "e1", "added", 0) && result_is("evil", "e2", "rejected", 0));
        CHECK(!inbox_has("evil", "e2.json")); /* (final and reported now) */
    }
    /* F3: a duplicate_check field that is not NFC (café decomposed) is refused: it could never equal
     * the stored (NFC) text */
    note_file("rubi", "nf", "{\"v\":1,\"id\":\"nf\",\"notetype\":{\"name\":\"Basic\"},\"deck\":\"Default\","
                            "\"fields\":{\"Front\":\"cafe\\u0301\"},\"duplicate_check\":{\"fields\":[\"Front\"]},"
                            "\"created\":1792399802}");
    CHECK(afv_inbox_add(&env, &a, &k) == 0 && result_is("rubi", "nf", "rejected", 0));
    /* the Inbox page's "for a newer app" rule, exported (anki-sync-ui) */
    {
        const char *later = "{\"v\":2,\"x\":[1]}", *dupkey = "{\"v\":2,\"v\":2}", *one = "{\"v\":1}", *bad = "{\"v\":2,";
        size_t mark = afv_arena_mark(&a);
        CHECK(afv_inbox_file_later(&a, later, strlen(later)) == 1);
        CHECK(afv_inbox_file_later(&a, dupkey, strlen(dupkey)) == 0 && afv_inbox_file_later(&a, one, strlen(one)) == 0);
        CHECK(afv_inbox_file_later(&a, bad, strlen(bad)) == 0);
        CHECK(afv_arena_mark(&a) == mark && afv_inbox_later_arena(AFV_INBOX_JSON_MAX) < 2048u * 1024u);
        /* N4: a file of thousands of keys in one object is checked in one pass, and a key twice among
         * them is still found */
        {
            static char many[60000];
            size_t at = (size_t)snprintf(many, sizeof(many), "{\"v\":2");
            for (int i = 0; i < 6000 && at + 16 < sizeof(many); i++)
                at += (size_t)snprintf(many + at, sizeof(many) - at, ",\"k%d\":1", i);
            snprintf(many + at, sizeof(many) - at, "}");
            CHECK(afv_inbox_file_later(&a, many, strlen(many)) == 1);
            snprintf(many + at, sizeof(many) - at, ",\"k17\":2}");
            CHECK(afv_inbox_file_later(&a, many, strlen(many)) == 0);
        }
    }
    /* F4: the GUID check first: a note with the GUID of the collection's 甲 and the keys of its 乙 is
     * exists (甲), not a duplicate of 乙 */
    f.notes[f.n_notes].nid = 1792399800001LL;
    f.notes[f.n_notes].ntid = 1001;
    snprintf(f.notes[f.n_notes].guid, sizeof(f.notes[0].guid), "GUID-KOU");
    snprintf(f.notes[f.n_notes].flds, sizeof(f.notes[0].flds), "甲\x1f" "こう");
    f.n_notes++;
    f.notes[f.n_notes].nid = 1792399800002LL;
    f.notes[f.n_notes].ntid = 1001;
    snprintf(f.notes[f.n_notes].guid, sizeof(f.notes[0].guid), "GUID-OTSU");
    snprintf(f.notes[f.n_notes].flds, sizeof(f.notes[0].flds), "乙\x1f" "おつ");
    f.n_notes++;
    note_file("rubi", "o4", "{\"v\":1,\"id\":\"o4\",\"guid\":\"GUID-KOU\",\"notetype\":{\"name\":\"Basic\"},\"deck\":\"Default\","
                            "\"fields\":{\"Front\":\"乙\",\"Back\":\"おつ\"},\"duplicate_check\":{\"fields\":[\"Front\",\"Back\"]},"
                            "\"created\":1792399801}");
    CHECK(afv_inbox_add(&env, &a, &k) == 0 && result_is("rubi", "o4", "exists", 0));
    /* E1: a first duplicate_check field that is empty once normalised compares nothing: no duplicate */
    f.notes[f.n_notes].nid = 1792399600000LL;
    f.notes[f.n_notes].ntid = 1001;
    snprintf(f.notes[f.n_notes].guid, sizeof(f.notes[0].guid), "EMPTY-FRONT");
    snprintf(f.notes[f.n_notes].flds, sizeof(f.notes[0].flds), "<img src=\"a.jpg\">\x1f" "same");
    f.n_notes++;
    note_file("rubi", "q1", "{\"v\":1,\"id\":\"q1\",\"notetype\":{\"name\":\"Basic\"},\"deck\":\"Default\","
                            "\"fields\":{\"Front\":\"<br>\",\"Back\":\"same\"},\"duplicate_check\":{\"fields\":[\"Front\",\"Back\"]},"
                            "\"created\":1792399601}");
    CHECK(afv_inbox_add(&env, &a, &k) == 0 && result_is("rubi", "q1", "added", 0));
    /* B1: an add that stopped while copying a note's media file left it half-copied; the journal
     * names the note, so the leftover is replaced and the note added (not rejected) */
    {
        char p[600];
        int found = 0;
        snprintf(f.media[f.n_media], 64, "half.jpg");
        snprintf(f.media_bytes[f.n_media], 64, "WHO"); /* (the first bytes of WHOLE) */
        f.n_media++;
        client_file("rubi", "media", "half.jpg", "WHOLE");
        snprintf(p, sizeof(p), "%s/private/inbox/rubi/.adding.json", root);
        put(p, "{\"v\":1,\"time_ms\":1792400000000,\"ids\":[\"h1\"]}");
        note_file("rubi", "h1", "{\"v\":1,\"id\":\"h1\",\"notetype\":{\"name\":\"Basic\"},\"deck\":\"Default\","
                                "\"fields\":{\"Front\":\"h\"},\"media\":[\"half.jpg\"],\"created\":1792399500}");
        CHECK(afv_inbox_add(&env, &a, &k) == 0 && result_is("rubi", "h1", "added", 0));
        for (int i = 0; i < f.n_media; i++)
            if (!strcmp(f.media[i], "half.jpg"))
                found = !strcmp(f.media_bytes[i], "WHOLE");
        CHECK(found);
        /* without the journal, a different file of that name is another program's: rejected */
        snprintf(f.media[f.n_media], 64, "theirs.jpg");
        snprintf(f.media_bytes[f.n_media], 64, "THEIRS");
        f.n_media++;
        client_file("rubi", "media", "theirs.jpg", "MINE");
        note_file("rubi", "h2", "{\"v\":1,\"id\":\"h2\",\"notetype\":{\"name\":\"Basic\"},\"deck\":\"Default\","
                                "\"fields\":{\"Front\":\"t\"},\"media\":[\"theirs.jpg\"],\"created\":1792399501}");
        CHECK(afv_inbox_add(&env, &a, &k) == 0 && result_is("rubi", "h2", "rejected", 0));
    }
    /* a stop between the final record and its report: the record says final, the report and the
     * inbox file are the old ones; the next run writes the report as the record has it, then removes
     * the inbox file */
    {
        char p[600];
        note_file("rubi", "s1", "{\"v\":1,\"id\":\"s1\",\"notetype\":{\"name\":\"Basic\"},\"deck\":\"Default\","
                                "\"fields\":{\"Front\":\"s\"},\"created\":1792399400}");
        snprintf(p, sizeof(p), "%s/private/inbox/rubi/s1.json", root);
        put(p, "{\"v\":1,\"id\":\"s1\",\"status\":\"added\",\"synced\":true,\"note_id\":1792399400000,\"time\":1,\"message\":\"\"}\n");
        snprintf(p, sizeof(p), "%s/outbox/rubi/s1.json", root);
        put(p, "{\"v\":1,\"id\":\"s1\",\"status\":\"added\",\"synced\":false,\"note_id\":1792399400000,\"time\":1,\"message\":\"\"}\n");
        f.adds = 0;
        CHECK(afv_inbox_add(&env, &a, &k) == 0 && f.adds == 0);
        CHECK(result_is("rubi", "s1", "added", 1) && !inbox_has("rubi", "s1.json"));
    }
}

/* ---------------- the extra roots (AGENTS.md, Security) ---------------- */

/* a test CA made for this test (openssl req -x509, P-256): its subject and SHA-256 fingerprint are
 * what openssl x509 -subject -fingerprint -sha256 printed */
static const char test_ca[] =
    "-----BEGIN CERTIFICATE-----\n"
    "MIIB0zCCAXmgAwIBAgIUTxQ89XtsOq6Engh/D8BrNilsDnowCgYIKoZIzj0EAwIw\n"
    "PzEUMBIGA1UECgwLRXhhbXBsZSBPcmcxDTALBgNVBAsMBFN5bmMxGDAWBgNVBAMM\n"
    "D0V4YW1wbGUgVGVzdCBDQTAeFw0yNjEwMTkxMjM5MTFaFw0zNjEwMTYxMjM5MTFa\n"
    "MD8xFDASBgNVBAoMC0V4YW1wbGUgT3JnMQ0wCwYDVQQLDARTeW5jMRgwFgYDVQQD\n"
    "DA9FeGFtcGxlIFRlc3QgQ0EwWTATBgcqhkjOPQIBBggqhkjOPQMBBwNCAAR3kI8C\n"
    "HryAZJJdJW+U9V2kgmCjtsS4V0J3tWSwaDsF1XTmqsymzKOnjraHG7G4Pls05udH\n"
    "KSq1qvjhSA17Dr7Io1MwUTAdBgNVHQ4EFgQUpifpEBFatsoKG5E8VwcqbInj4FMw\n"
    "HwYDVR0jBBgwFoAUpifpEBFatsoKG5E8VwcqbInj4FMwDwYDVR0TAQH/BAUwAwEB\n"
    "/zAKBggqhkjOPQQDAgNIADBFAiEApYxuc+5ZA8ZtwHe1lDKV6yhNHgnIdKNT2SSq\n"
    "YB0vjw8CIH6huGd+3FGvnKy3+kuMB7JxLPHcE1xva9tSZaGNLJO/\n"
    "-----END CERTIFICATE-----\n";

static void test_roots(void)
{
    AfvArena a;
    AfvExtraRoots er;
    char two[2048], sha[65];
    afv_arena_init(&a, arena_mem, sizeof(arena_mem));
    CHECK(afv_host_is_ankiweb("sync.ankiweb.net") && afv_host_is_ankiweb("ankiweb.net") &&
          afv_host_is_ankiweb("SYNC.AnkiWeb.NET") && afv_host_is_ankiweb("sync.ankiweb.net.") &&
          afv_host_is_ankiweb("a.b.ankiweb.net"));
    CHECK(!afv_host_is_ankiweb("ankiweb.net.example.org") && !afv_host_is_ankiweb("myankiweb.net") &&
          !afv_host_is_ankiweb("anki.example.org") && !afv_host_is_ankiweb("localhost"));
    CHECK(afv_roots_info(test_ca, sizeof(test_ca) - 1, &a, &er) == 0);
    CHECK(er.present == 1 && er.certs == 1);
    CHECK(!strcmp(er.subject, "O=Example Org, OU=Sync, CN=Example Test CA"));
    CHECK(!strcmp(er.fingerprint, "20:FD:04:0B:5F:5E:2C:47:7E:2A:F7:F6:90:94:BE:CA:B6:9C:90:BC:07:19:76:B8:15:6D:F6:83:A0:96:7D:1D"));
    afv_roots_sha256_hex(test_ca, sizeof(test_ca) - 1, sha);
    CHECK(!strcmp(er.file_sha256, sha) && strlen(sha) == 64);
    snprintf(two, sizeof(two), "%s%s", test_ca, test_ca);
    CHECK(afv_roots_info(two, strlen(two), &a, &er) == 0 && er.certs == 2 && strcmp(er.file_sha256, sha));
    CHECK(afv_roots_info("not a pem", 9, &a, &er) == 0 && !er.present && !er.certs);
    {
        /* a damaged body: no crash, nothing read past it */
        char bad[sizeof(test_ca)];
        memcpy(bad, test_ca, sizeof(test_ca));
        memset(bad + 40, '!', 20);
        CHECK(afv_roots_info(bad, sizeof(bad) - 1, &a, &er) == 0 && !er.present && er.certs == 1);
        memcpy(bad, test_ca, sizeof(test_ca));
        bad[100] = 'A';
        bad[101] = 'A';
        CHECK(afv_roots_info(bad, sizeof(bad) - 1, &a, &er) == 0); /* (a valid base64, a wrong DER: walked safely) */
    }
}


/* ---------------- the account (src/core/account.c; feat/app-ui's host/tests/test_account.c cases) ---------------- */

/* A file system with faults: the k-th mutating call fails alone (fi_fail_at), or every one from the
 * k-th on does nothing (fi_dead_from: a power cut, the next start sees the card as it was then); a
 * removal of a name ending with fi_fail_remove fails; listing and syncing can fail. */
static int fi_calls, fi_fail_at, fi_dead_from, fi_fail_list, fi_fail_sync;
static const char *fi_fail_remove;

static int fi_step(void)
{
    fi_calls++;
    return (fi_dead_from && fi_calls >= fi_dead_from) || (fi_fail_at && fi_calls == fi_fail_at);
}
static int fi_open(void *ud, const char *path, int mode, void **fh)
{
    if (mode == 'w' && fi_step())
        return AFV_E_SYNC_LOCAL;
    return base_fs.open(ud, path, mode, fh);
}
static int fi_write(void *ud, void *fh, const void *buf, size_t n)
{
    return fi_step() ? AFV_E_SYNC_LOCAL : base_fs.write(ud, fh, buf, n);
}
static int fi_close(void *ud, void *fh, int flush)
{
    int bad = flush && fi_step(), rc = base_fs.close(ud, fh, flush); /* (the handle always goes) */
    return bad ? AFV_E_SYNC_LOCAL : rc;
}
static int fi_rename(void *ud, const char *from, const char *to)
{
    return fi_step() ? AFV_E_SYNC_LOCAL : base_fs.rename(ud, from, to);
}
static int fi_remove(void *ud, const char *path)
{
    size_t n = strlen(path), k = fi_fail_remove ? strlen(fi_fail_remove) : 0;
    if (k && n >= k && !strcmp(path + n - k, fi_fail_remove) && (n == k || path[n - k - 1] == '/'))
        return AFV_E_SYNC_LOCAL;
    return fi_step() ? AFV_E_SYNC_LOCAL : base_fs.remove(ud, path);
}
static int fi_sync(void *ud, const char *path)
{
    if (fi_fail_sync)
        return AFV_E_SYNC_LOCAL;
    return fi_step() ? AFV_E_SYNC_LOCAL : base_fs.sync(ud, path);
}
static int fi_mkdir(void *ud, const char *dir)
{
    return fi_step() ? AFV_E_SYNC_LOCAL : base_fs.mkdir(ud, dir);
}
static int fi_list(void *ud, const char *dir, int (*fn)(void *ctx, const char *name, int is_dir), void *ctx)
{
    return fi_fail_list ? AFV_E_SYNC_LOCAL : base_fs.list(ud, dir, fn, ctx);
}

static char aroot[400];
static AfvFs afs;

#define SERVER "https://anki.example.net/"
#define USER "learner@example.org"
#define HKEY "0123456789abcdef0123456789abcdef01234567"
#define USER2 "second"
#define HKEY2 "fedcba9876543210fedcba9876543210fedcba98"

static void areset(void)
{
    char p[500];
    rm_rf(aroot);
    mkdir(aroot, 0755);
    snprintf(p, sizeof(p), "%s/private", aroot);
    mkdir(p, 0755);
    fi_calls = fi_fail_at = fi_dead_from = fi_fail_list = fi_fail_sync = 0;
    fi_fail_remove = NULL;
}

static void acc_set(AfvAccount *a, const char *endpoint, const char *user, const char *hkey)
{
    memset(a, 0, sizeof(*a));
    snprintf(a->endpoint, sizeof(a->endpoint), "%s", endpoint);
    snprintf(a->user, sizeof(a->user), "%s", user);
    snprintf(a->hkey, sizeof(a->hkey), "%s", hkey);
}

static void apath(char *out, size_t cap, const char *name)
{
    snprintf(out, cap, "%s/private/%s", aroot, name);
}

static void aput(const char *name, const void *data, size_t n)
{
    char p[500];
    FILE *f;
    apath(p, sizeof(p), name);
    f = fopen(p, "wb");
    if (f) {
        fwrite(data, 1, n, f);
        fclose(f);
    }
}

static int acopies(void)
{
    char p[500];
    DIR *d;
    struct dirent *e;
    int n = 0;
    snprintf(p, sizeof(p), "%s/private", aroot);
    if (!(d = opendir(p)))
        return 0;
    while ((e = readdir(d)))
        n += !strncmp(e->d_name, "account.json", 12);
    closedir(d);
    return n;
}

/* 0: the account with this user (NULL: none); -1 unreadable */
static int aholds(const char *user)
{
    AfvAccount a;
    int rc = afv_account_read(&base_fs, aroot, &a);
    if (rc < 0)
        return -1;
    if (!user)
        return rc == 1 ? 0 : 1;
    return rc == 0 && !strcmp(a.user, user) && !strcmp(a.hkey, !strcmp(user, USER) ? HKEY : HKEY2) ? 0 : 1;
}

static void test_account(void)
{
    AfvAccount a, b;
    char p[500], text[4096];
    FILE *f;
    size_t n;
    afs = base_fs;
    afs.open = fi_open;
    afs.write = fi_write;
    afs.close = fi_close;
    afs.rename = fi_rename;
    afs.remove = fi_remove;
    afs.sync = fi_sync;
    afs.mkdir = fi_mkdir;
    afs.list = fi_list;
    snprintf(aroot, sizeof(aroot), "%s/acct", tmpdir);
    /* a round trip: the documented object; a second write replaces it; the longest values, escapes,
     * Japanese, the pin; another key order and white space read too */
    areset();
    CHECK(afv_account_read(&afs, aroot, &a) == 1);
    acc_set(&a, SERVER, USER, HKEY);
    CHECK(afv_account_write(&afs, aroot, &a) == 0);
    apath(p, sizeof(p), "account.json");
    f = fopen(p, "rb");
    n = f ? fread(text, 1, sizeof(text) - 1, f) : 0;
    if (f)
        fclose(f);
    text[n] = 0;
    CHECK(!strcmp(text, "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":\"" USER "\",\"hkey\":\"" HKEY "\"}\n"));
    CHECK(aholds(USER) == 0 && acopies() == 1);
    acc_set(&a, "", USER2, HKEY2);
    CHECK(afv_account_write(&afs, aroot, &a) == 0 && aholds(USER2) == 0 && acopies() == 1);
    CHECK(afv_account_read(&afs, aroot, &b) == 0 && !strcmp(b.endpoint, AFV_ANKIWEB));
    memset(&a, 0, sizeof(a));
    memcpy(a.endpoint, "https://", 8);
    memset(a.endpoint + 8, 'e', sizeof(a.endpoint) - 9);
    memset(a.user, '"', sizeof(a.user) - 1);
    memset(a.hkey, '\\', sizeof(a.hkey) - 1);
    memset(a.roots_sha256, 'a', 64);
    memset(a.roots_host, 'h', sizeof(a.roots_host) - 1);
    CHECK(afv_account_write(&afs, aroot, &a) == 0 && afv_account_read(&afs, aroot, &b) == 0 && !memcmp(&a, &b, sizeof(a)));
    acc_set(&a, SERVER, "学習者 \"テスト\" \\ ユーザー", HKEY);
    CHECK(afv_account_write(&afs, aroot, &a) == 0 && afv_account_read(&afs, aroot, &b) == 0 && !strcmp(b.user, a.user));
    {
        const char *t = " \r\n{ \"hkey\" : \"" HKEY "\",\n \"user\": \"" USER "\", \"v\": 1, \"endpoint\": \"" SERVER "\" }\n\n";
        aput("account.json", t, strlen(t));
        CHECK(aholds(USER) == 0);
    }
    /* values refused before anything is written */
    {
        static const char *const bad[][3] = {
            {"https://a b/", USER, HKEY}, {"https://a\tb/", USER, HKEY}, {"https://\xC3\xA4.example/", USER, HKEY},
            {SERVER, "", HKEY}, {SERVER, "a\nb", HKEY}, {SERVER, "a\x7f", HKEY}, {SERVER, "\xc2\x85", HKEY},
            {SERVER, "\xff\xfe", HKEY}, {SERVER, "a\xe3\x81", HKEY}, {SERVER, USER, ""}, {SERVER, USER, "a b"},
            {SERVER, USER, "\x01"}};
        char longest[400];
        areset();
        for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
            acc_set(&a, bad[i][0], bad[i][1], bad[i][2]);
            CHECK(afv_account_write(&afs, aroot, &a) == AFV_E_PARSE);
        }
        acc_set(&a, SERVER, USER, HKEY);
        memcpy(a.roots_sha256, "ABC", 4); /* (not 64 lower-case hex) */
        snprintf(a.roots_host, sizeof(a.roots_host), "localhost");
        CHECK(afv_account_write(&afs, aroot, &a) == AFV_E_PARSE);
        memset(longest, 'a', sizeof(longest) - 1);
        longest[sizeof(longest) - 1] = 0;
        memcpy(longest, "https://", 8);
        memset(&a, 0, sizeof(a));
        memcpy(a.endpoint, longest, sizeof(a.endpoint) - 1); /* (no room for the NUL: a too-long value) */
        a.endpoint[sizeof(a.endpoint) - 1] = 'x';
        snprintf(a.user, sizeof(a.user), USER);
        snprintf(a.hkey, sizeof(a.hkey), HKEY);
        CHECK(afv_account_write(&afs, aroot, &a) != 0);
        CHECK(fi_calls == 0 && acopies() == 0); /* (nothing touched) */
    }
    /* every file that is not exactly an account of version 1 is unreadable */
    {
        static const char *const bad[] = {
            "", " \n", "hello", "null", "[]", "[{\"v\":1}]", "\"text\"", "1", "{}", "{\"v\":1}",
            "{\"endpoint\":\"" SERVER "\",\"user\":\"" USER "\",\"hkey\":\"" HKEY "\"}",
            "{\"v\":2,\"endpoint\":\"" SERVER "\",\"user\":\"" USER "\",\"hkey\":\"" HKEY "\"}",
            "{\"v\":\"1\",\"endpoint\":\"" SERVER "\",\"user\":\"" USER "\",\"hkey\":\"" HKEY "\"}",
            "{\"v\":1.0,\"endpoint\":\"" SERVER "\",\"user\":\"" USER "\",\"hkey\":\"" HKEY "\"}",
            "{\"v\":-1,\"endpoint\":\"" SERVER "\",\"user\":\"" USER "\",\"hkey\":\"" HKEY "\"}",
            "{\"v\":true,\"endpoint\":\"" SERVER "\",\"user\":\"" USER "\",\"hkey\":\"" HKEY "\"}",
            "{\"v\":1,\"user\":\"" USER "\",\"hkey\":\"" HKEY "\"}",
            "{\"v\":1,\"endpoint\":\"" SERVER "\",\"hkey\":\"" HKEY "\"}",
            "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":\"" USER "\"}",
            "{\"v\":1,\"endpoint\":7,\"user\":\"" USER "\",\"hkey\":\"" HKEY "\"}",
            "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":[\"" USER "\"],\"hkey\":\"" HKEY "\"}",
            "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":\"" USER "\",\"hkey\":null}",
            "{\"v\":1,\"endpoint\":\"\",\"user\":\"" USER "\",\"hkey\":\"" HKEY "\"}",
            "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":\"\",\"hkey\":\"" HKEY "\"}",
            "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":\"" USER "\",\"hkey\":\"\"}",
            "{\"v\":1,\"endpoint\":\"https://a b/\",\"user\":\"" USER "\",\"hkey\":\"" HKEY "\"}",
            "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":\"a\\nb\",\"hkey\":\"" HKEY "\"}",
            "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":\"a\\u0000b\",\"hkey\":\"" HKEY "\"}",
            "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":\"a\\u001fb\",\"hkey\":\"" HKEY "\"}",
            "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":\"a\\tb\",\"hkey\":\"" HKEY "\"}",
            "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":\"\xff\",\"hkey\":\"" HKEY "\"}",
            "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":\"" USER "\",\"hkey\":\"a b\"}",
            "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":\"" USER "\",\"hkey\":\"" HKEY "\",\"last_sync\":5}",
            "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":\"" USER "\",\"hkey\":\"" HKEY "\",\"password\":\"x\"}",
            "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":\"" USER "\",\"hkey\":\"" HKEY "\",\"hkey\":\"" HKEY2 "\"}",
            "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":\"" USER "\",\"hkey\":\"" HKEY "\",\"roots_sha256\":\"" HKEY "\"}",
            "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":\"" USER "\",\"hkey\":\"" HKEY "\"}{}",
            "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":\"" USER "\",\"hkey\":\"" HKEY "\"} x",
            "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":\"" USER "\",\"hkey\":\"" HKEY "\""};
        char whole[1024];
        static char big[AFV_ACCOUNT_MAX + 64];
        const char *valid = "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":\"" USER "\",\"hkey\":\"" HKEY "\"}";
        areset();
        for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
            aput("account.json", bad[i], strlen(bad[i]));
            CHECK(aholds(USER) == -1);
        }
        memcpy(whole, valid, strlen(valid));
        whole[30] = 0; /* a NUL byte inside */
        aput("account.json", whole, strlen(valid));
        CHECK(aholds(USER) == -1);
        acc_set(&a, SERVER, USER, HKEY);
        CHECK(afv_account_write(&afs, aroot, &a) == 0);
        apath(p, sizeof(p), "account.json");
        f = fopen(p, "rb");
        n = f ? fread(whole, 1, sizeof(whole), f) : 0;
        if (f)
            fclose(f);
        for (size_t cut = 0; cut + 1 < n; cut++) { /* every cut but the last line break's */
            aput("account.json", whole, cut);
            if (aholds(USER) != -1) {
                CHECK(!"a cut file read as an account");
                break;
            }
        }
        aput("account.json", whole, n - 1);
        CHECK(aholds(USER) == 0);
        n = strlen(valid);
        memcpy(big, valid, n);
        memset(big + n, ' ', sizeof(big) - n);
        aput("account.json", big, AFV_ACCOUNT_MAX + 1);
        CHECK(aholds(USER) == -1); /* one byte over */
        aput("account.json", big, AFV_ACCOUNT_MAX);
        CHECK(aholds(USER) == 0); /* at the limit */
        memset(big, '[', AFV_ACCOUNT_MAX);
        aput("account.json", big, AFV_ACCOUNT_MAX);
        CHECK(aholds(USER) == -1); /* nested brackets */
        apath(p, sizeof(p), "account.json");
        remove(p);
        mkdir(p, 0755);
        CHECK(aholds(USER) == -1); /* a folder where the file should be */
        rmdir(p);
        aput("account.json.old", "{\"v\":1}", 7);
        CHECK(aholds(USER) == -1); /* only the .old, malformed too */
        aput("account.json.old", valid, strlen(valid));
        CHECK(aholds(USER) == 0); /* only the .old: a write stopped between its renames */
    }
    /* a failure, and a power cut, at each mutating call of a write: the old account or the new one */
    for (int old = 0; old < 2; old++)
        for (int left = 0; left < 2; left++) {
            int total;
            areset();
            if (old) {
                acc_set(&a, SERVER, USER, HKEY);
                CHECK(afv_account_write(&afs, aroot, &a) == 0);
            }
            if (left) { /* a leftover .old of an earlier write, the old account */
                const char *t = "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":\"" USER "\",\"hkey\":\"" HKEY "\"}";
                aput("account.json.old", t, strlen(t));
            }
            fi_calls = 0;
            acc_set(&a, "", USER2, HKEY2);
            CHECK(afv_account_write(&afs, aroot, &a) == 0);
            total = fi_calls;
            for (int k = 1; k <= total + 1; k++)
                for (int cut = 0; cut < 2; cut++) {
                    int rc, now;
                    areset();
                    if (old) {
                        acc_set(&a, SERVER, USER, HKEY);
                        CHECK(afv_account_write(&afs, aroot, &a) == 0);
                    }
                    if (left) {
                        const char *t = "{\"v\":1,\"endpoint\":\"" SERVER "\",\"user\":\"" USER "\",\"hkey\":\"" HKEY "\"}";
                        aput("account.json.old", t, strlen(t));
                    }
                    fi_calls = 0;
                    if (cut)
                        fi_dead_from = k;
                    else
                        fi_fail_at = k;
                    acc_set(&a, "", USER2, HKEY2);
                    rc = afv_account_write(&afs, aroot, &a);
                    fi_dead_from = fi_fail_at = 0; /* (the next start: the card works) */
                    now = aholds(USER2) == 0 ? 2 : aholds(USER) == 0 ? 1 : aholds(NULL) == 0 ? 0 : -1;
                    if (now < 0 || (now == 0 && (old || left)) || (now == 1 && !old && !left) || (rc == 0 && now != 2)) {
                        fprintf(stderr, "FAIL account write: old %d left %d call %d %s: rc %d, now %d\n", old, left, k,
                                cut ? "power cut" : "failure", rc, now);
                        failures++;
                    }
                    checks++;
                }
        }
    /* sign-out: every copy goes, folders and other files stay; a removal that fails is said */
    {
        static const char *const names[] = {"account.json", "account.json.tmp", "account.json.old", "account.json.bak"};
        areset();
        CHECK(afv_account_remove(&afs, aroot) == 0);
        acc_set(&a, SERVER, USER, HKEY);
        CHECK(afv_account_write(&afs, aroot, &a) == 0);
        aput("account.json.tmp", "{", 1);
        aput("account.json.bak", HKEY, strlen(HKEY));
        aput("account.json.tmp-2", HKEY, strlen(HKEY));
        aput("account.json.old", HKEY2, strlen(HKEY2));
        aput("collection.anki2", "SQLite format 3", 15);
        aput("accounts.txt", "not ours", 8);
        apath(p, sizeof(p), "account.json.d");
        mkdir(p, 0755);
        CHECK(afv_account_remove(&afs, aroot) == 0);
        CHECK(acopies() == 1 && exists(p) && aholds(NULL) == 0); /* (the folder stays) */
        apath(p, sizeof(p), "collection.anki2");
        CHECK(exists(p));
        for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
            acc_set(&a, SERVER, USER, HKEY);
            CHECK(afv_account_write(&afs, aroot, &a) == 0);
            aput("account.json.tmp", HKEY, strlen(HKEY));
            aput("account.json.bak", HKEY, strlen(HKEY));
            aput("account.json.old", HKEY, strlen(HKEY));
            fi_fail_remove = names[i];
            CHECK(afv_account_remove(&afs, aroot) == AFV_E_SYNC_LOCAL);
            fi_fail_remove = NULL;
            CHECK(acopies() == 2); /* (the folder and the one that could not go) */
            CHECK(afv_account_remove(&afs, aroot) == 0 && acopies() == 1);
        }
        acc_set(&a, SERVER, USER, HKEY);
        CHECK(afv_account_write(&afs, aroot, &a) == 0);
        fi_fail_list = 1;
        CHECK(afv_account_remove(&afs, aroot) == AFV_E_SYNC_LOCAL && aholds(NULL) == 0);
        fi_fail_list = 0;
        CHECK(afv_account_write(&afs, aroot, &a) == 0);
        fi_fail_sync = 1;
        CHECK(afv_account_remove(&afs, aroot) == AFV_E_SYNC_LOCAL && aholds(NULL) == 0);
        fi_fail_sync = 0;
    }
    /* the endpoint's one grammar (audit-afv-app F1: h6/url_probes.txt's cases and more) */
    {
        static const char *const refused[] = {
            "https://alice:s3cret@anki.example.net/", "https://u:p@ss@anki.example.net/",
            "https://sync.ankiweb.net\\@evil.example/", "https://evil.example\\@sync.ankiweb.net/",
            "https://sync.ankiweb%2Enet/", "https://anki.example.net/?a=b", "https://anki.example.net:notaport/",
            "Https://anki.example.net/", "https://anki.example.net\\users\\alice", "http://anki.example.net/",
            "https://anki.example.net/#x", "https://", "https://.a/", "https://a./", "https://a..b/", "https://-a/",
            "https://a:0/", "https://a:65536/", "https://a:/", "https://[]/", "https://[::1/", "https://a b/",
            "https://a/b c", "https://a/%41", "ftp://a/", "anki.example.net", ""};
        static const char *const taken[][2] = {
            {"https://[::1]:27701/", "https://[::1]:27701/"},
            {"https://anki.example.net/sync-prefix", "https://anki.example.net/sync-prefix"},
            {"https://ANKI.Example.NET:27701/", "https://anki.example.net:27701/"},
            {"https://sync.ankiweb.net/", "https://sync.ankiweb.net/"}, {"https://192.168.1.10:8080/", "https://192.168.1.10:8080/"},
            {"https://localhost:58677/", "https://localhost:58677/"}, {"https://[2001:DB8::1]/", "https://[2001:db8::1]/"},
            {"https://a.b/c_d/~e-f/", "https://a.b/c_d/~e-f/"}};
        char out[AFV_ENDPOINT_MAX];
        for (size_t i = 0; i < sizeof(refused) / sizeof(refused[0]); i++)
            if (afv_endpoint_ok(refused[i])) {
                fprintf(stderr, "FAIL endpoint taken: %s\n", refused[i]);
                failures++;
            }
        checks++;
        for (size_t i = 0; i < sizeof(taken) / sizeof(taken[0]); i++)
            CHECK(afv_endpoint_ok(taken[i][0]) && !afv_endpoint_lower(taken[i][0], out, sizeof(out)) && !strcmp(out, taken[i][1]));
        /* a stored account whose endpoint breaks the grammar, or has capitals in its host, is unreadable */
        areset();
        {
            const char *t = "{\"v\":1,\"endpoint\":\"https://evil.example\\\\@sync.ankiweb.net/\",\"user\":\"" USER "\",\"hkey\":\"" HKEY "\"}";
            aput("account.json", t, strlen(t));
            CHECK(aholds(USER) == -1);
        }
        {
            const char *t = "{\"v\":1,\"endpoint\":\"https://ANKI.example.net/\",\"user\":\"" USER "\",\"hkey\":\"" HKEY "\"}";
            aput("account.json", t, strlen(t));
            CHECK(aholds(USER) == -1);
        }
        acc_set(&a, "https://evil.example\\@sync.ankiweb.net/", USER, HKEY);
        CHECK(afv_account_write(&afs, aroot, &a) == AFV_E_PARSE);
    }
    /* a server's new endpoint (mutant M13): the pin goes when the host changes, stays on the same host */
    {
        AfvAccount m;
        acc_set(&m, "https://anki.example.net/", USER, HKEY);
        memset(m.roots_sha256, 'a', 64);
        snprintf(m.roots_host, sizeof(m.roots_host), "anki.example.net");
        CHECK(afv_account_follow(&m, "https://anki.example.net/") == 0 && m.roots_sha256[0]);
        CHECK(afv_account_follow(&m, "https://ANKI.example.net/sync/") == 1 && m.roots_sha256[0] &&
              !strcmp(m.endpoint, "https://anki.example.net/sync/"));
        CHECK(afv_account_follow(&m, "https://evil\\@anki.example.net/") == AFV_E_PARSE &&
              !strcmp(m.endpoint, "https://anki.example.net/sync/"));
        CHECK(afv_account_follow(&m, "https://other.example.net/") == 2 && !m.roots_sha256[0] && !m.roots_host[0] &&
              !strcmp(m.endpoint, "https://other.example.net/"));
    }
    /* the host name: never a path, a port, a user name or a password */
    {
        static const char *const cases[][2] = {
            {"https://sync.ankiweb.net/", "sync.ankiweb.net"}, {"https://sync14.ankiweb.net/sync/", "sync14.ankiweb.net"},
            {"https://anki.example.net:27701/private/path/", "anki.example.net"},
            {"https://user:secret@anki.example.net:27701/x", "anki.example.net"}, {"https://a@b@host.example/", "host.example"},
            {"http://192.168.1.10:8080/", "192.168.1.10"}, {"https://[2001:db8::1]:27701/", "[2001:db8::1]"},
            {"https://host?x=y", "host"}, {"https://host#frag", "host"}, {"ftp://host/", ""}, {"host.example", ""}, {"", ""},
            {"https://", ""}};
        char host[64], tiny[5];
        for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
            afv_endpoint_host(cases[i][0], host, sizeof(host));
            CHECK(!strcmp(host, cases[i][1]));
        }
        afv_endpoint_host("https://anki.example.net/", tiny, sizeof(tiny));
        CHECK(!strcmp(tiny, "anki"));
        afv_endpoint_host(NULL, host, sizeof(host));
        CHECK(!host[0]);
    }
    rm_rf(aroot);
}

int main(void)
{
    snprintf(tmpdir, sizeof(tmpdir), "%s/afv-unit-%d", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp", (int)getpid());
    rm_rf(tmpdir);
    mkdir(tmpdir, 0755);
    test_names();
    test_json();
    test_old_rule();
    test_inbox();
    test_roots();
    afv_fs_posix(&base_fs);
    test_account();
    rm_rf(tmpdir);
    printf("unit: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
