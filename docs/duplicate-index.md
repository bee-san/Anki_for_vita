# The duplicate index, version 1

How Anki for Vita tells another app ("a client") offline which words are already in the user's
collection. The client asks once for an index of the fields it cares about; after every sync that
leaves the collection in step with the server, the app writes that index; the client reads it
whenever it likes, with no network and no help from the app. [docs/interface.md](interface.md) has
the files' places; this document is the exact format, so that a client's reader can be written and
tested on its own. The reference implementation is [`tools/afv_index.py`](../tools/afv_index.py);
the app's builder is `src/index/afv_index.c`, a client's lookup in C `src/index/afv_index_lookup.c`.
Their files are the same bytes (`tests/index`).

Integers are little-endian. "SHA-256" is FIPS 180-4's. `BE64(d)` is the first 8 bytes of a digest
read as a big-endian number, `BE32(d)` the first 4.

## The request: `ROOT/index/<client>.request.json`

```json
{"v": 1, "notetypes": [], "key": "Expression", "reading": "ExpressionReading"}
```

The client writes it (atomically, as every interface file) and rewrites it only to ask for other
fields. The app reads it as strict JSON (RFC 8259: no `NaN`, no BOM) under the interface's rules for
its JSON files: UTF-8 that Python's strict decoder accepts, at most 64 KiB, at most 64 nested
containers, no key twice in any object (keys compared as their decoded text), and no NUL (U+0000)
and no lone surrogate (an escape such as `\ud800`) in any string. It takes the file as a request
only when all of this holds; otherwise, a `v` it does not know included, it builds no index for that
client:

- the top level is an object; keys it does not know are ignored;
- `"v"` is the number `1`, written so (not `1.0`, not `true`);
- `"key"`: a string of 1-128 bytes of UTF-8, the key field's name;
- `"reading"` (optional): a string of 0-128 bytes, the reading field's name; `""` or `null` for none;
- `"notetypes"` (optional): an array of at most 16 strings of 1-128 bytes, the note types to index by
  name; empty or absent: every note type that has the key field;
- no name holds a character below U+0020 or U+007F (an escaped one neither).

Names are matched ignoring ASCII case (A-Z = a-z); everything else must be equal byte for byte.
(Anki's own uniqueness of names ignores Unicode case: names that differ only so are not expected.)

### The request's hash

```
BE64(SHA-256(0x03 || lower(key) || 0x1F || lower(reading) || 0x1E || t1 || 0x1E || t2 ...))
```

where `lower` folds ASCII A-Z only and `t1, t2, ...` are the note types' names, `lower`ed, in
ascending byte order, each once. Two requests that are equal once normalised so (the same key,
reading and note type names, ASCII case and order aside) have the same hash. Requests that only
happen to index the same notes may not: `[]` and `["Lapis"]` hash differently even in a collection
whose only note type with the field is Lapis. The index's header carries it, so a client can tell
that an index is the one it asked for. For the request above it is `050ce21040448110`; with
`"notetypes": ["Lapis"]`, `a655ea21cddf8c3b`.

## The keys

A note gives at most one key. It gives none when its note type is not one the request names, the
type has no key field, the note has fewer fields than that, the key field is longer than 4,096
bytes (the builder's statistics count these as `too_long`; the header does not), or the key field
is empty once normalised.

Let F be the note's key field normalised as a form, and R its reading field normalised as a reading
(empty when the request names no reading field, the note type has none, the note has fewer fields
than the reading field's position, or the field is empty once normalised; a reading field over
4,096 bytes gives the note no key). Then the note's key is

- with R not empty, the pair key: `(K_F & 0xFFFFFFFF00000000) | BE32(SHA-256(0x02 || F || 0x1F || R))`;
- otherwise the form key `K_F = BE64(SHA-256(0x01 || F))`.

A pair key keeps the top 32 bits of its form's key, so a word's two keys fall in the same bucket.
For 猫 (form) with the reading ねこ: `K_F = c26efe5d3e6897ee`, the pair key `c26efe5dbf385828`.

### Normalisation of a field

A field is Anki's field HTML, as `notes.flds` holds it (the fields joined by 0x1F). It is changed
byte by byte in three passes; nothing grows.

1. **HTML** (after rslib `text.rs` `strip_html`), in one scan left to right, each thing where it
   stands:
   - at a `<`, in this order: `<!--` up to the first `-->` is removed; `<style` or `<script` (ASCII
     case ignored), up to the first `>` after it and then the first `</style>` (or `</script>`, ASCII
     case ignored too) after that, is removed with everything between; otherwise `<` up to the
     first `>` is removed (a tag); a `<` with no `>` after it stays;
   - at a `&`, an entity written whole is decoded: `&nbsp;` `&amp;` `&lt;` `&gt;` `&quot;` `&apos;`
     (case-sensitive), and `&#` + 1-7 decimal digits + `;` or `&#x` (or `&#X`) + 1-6 hex digits + `;`
     with a value from 1 to U+10FFFF that is not a surrogate. Anything else stays as written: other
     named entities (Anki decodes every HTML entity; Anki and Yomitan write fields with only these),
     and an entity a tag interrupts (`&am<i></i>p;` stays `&amp;` here, where Anki, which strips
     first, decodes it to `&`);
   - each whitespace character, as written or decoded (ASCII 9-13 and 32, U+00A0 as `C2 A0`, U+3000
     as `E3 80 80`), becomes one space (0x20).
2. **Sound tags and furigana**: `[sound:` up to the first `]` is removed. Otherwise a `[` with a `]`
   after it (the first `]`: `a[]b]` is not a group) and at least one byte between them, and a
   non-empty *base* before it, is a furigana group `base[text]`. The base is what the output holds
   since the last space, the last group or the start (a `>` does not end it: in `x>y[z]` the base is
   `x>y`, where Anki's pattern stops at `>`). The group becomes its base (a form) or its text (a
   reading), and a space before the base is removed with it (Anki's `{{furigana:}}` and `{{kana:}}`
   pattern `" ?([^ >]+?)\[(.+?)\]"` on text whose HTML is gone).
   So `日本[にほん] 語[ご]` is `日本語` as a form, `にほんご` as a reading.
3. **Folding**, reading the bytes left to right: a byte E0-EF followed by two bytes 80-BF is read
   whole, as the code point its bits give (an overlong form too: `E0 80 89` reads as a tab); the two
   bytes `C2 A0` read as U+00A0; any other byte is read alone. A whitespace character so read
   (U+0009-U+000D, U+0020, U+00A0, U+3000) is a space; runs of spaces become one, and none is left
   at either end. U+FF01-U+FF5E become ASCII (U+FEE0 less: `ＡＢＣ！` is `ABC!`). In a reading,
   katakana U+30A1-U+30F6 and U+30FD-U+30FE become hiragana (0x60 less: `コーヒー` is `こーひー`; ー is
   not katakana here and stays). Everything else keeps its bytes (invalid UTF-8 too).

There is no Unicode normalisation: Anki stores fields in NFC, and a client gives its words in NFC
too (a decomposed `か゛` is not `が`).

### A client's keys of a word

A client holds a plain word (say a dictionary form and its reading), not HTML. Its keys are those of
the word written into a field with HTML escaping (`&` `<` `>` `"` as entities, as Anki's editor and
Yomitan write fields), normalised as above, which on plain text is pass 3 alone. With one rule: a
word that holds an ASCII `[` has no form key (a field with one would be read as furigana), and a
reading that holds one gives no pair key. `src/index/afv_index_lookup.c` `afv_index_keys` does it
without copying the word (`feed`).

A word (form, reading) is **in the collection** when its pair key is in the index, or its form key is
(a note with that form and no reading). A note gives one key, so a client looks a word up with its
reading: a form looked up alone does not find the notes that have a reading.

"Not there" does not prove that no note has the word when:
- the header's flag bit 0 is clear, or its cap counts or `lost` are not 0 (keys were left out);
- the note's field is over 4,096 bytes, or empty once normalised (it has no key);
- the client's word, HTML-escaped, is over 4,096 bytes (no note can have its key);
- the client looks the form up without the reading its notes have.

For a client that saves a card unless the word is there (Rubi), each of these only means the card
is saved: the safe side.

### The same normalisation in `duplicate_check`

An inbox note's `duplicate_check` ([docs/interface.md](interface.md)) compares fields after this
normalisation: the first listed field as an index key (normalised as a form), the second, when there
is one, as its reading (normalised as a reading: furigana reduced to the reading, katakana folded to
hiragana), and any others as keys. A field over 4,096 bytes, or empty once normalised (for example
one that holds only a picture), is not compared, so the check finds no note, as such a field gives
the index no key. The code is the index's own:
`afv_index_normalize(s, n, reading)` in `src/index/afv_index.h`, `normalize(field, reading)` in
`tools/afv_index.py`, reading 1 (True) for the second field only.

## The file: `ROOT/index/<client>.idx`

```
header   128 B
dir      (2^B + 1) x u32
keys     N x u64
```

and its size is exactly `128 + 4 (2^B + 1) + 8 N` bytes.

| Offset | Size | Field |
| ---: | ---: | --- |
| 0 | 8 | magic `AFVINDEX` |
| 8 | 4 | version, 1 |
| 12 | 4 | the header's size, 128 |
| 16 | 4 | N, the keys in the file |
| 20 | 4 | B, the bucket bits (0-16) |
| 24 | 4 | the largest bucket's keys (at most 64) |
| 28 | 4 | flags: bit 0 set when every keyed note's key was considered (the builder held them all) |
| 32 | 8 | the collection's modification time (`col.mod`, ms since 1970; 0 unknown) |
| 40 | 8 | when the index was built (ms since 1970; 0 unknown) |
| 48 | 4 | the notes of the index's note types read (those the request names, or every note type, that have the key field) |
| 52 | 4 | the notes that gave a key ("keyed") |
| 56 | 4 | distinct keys left out by the cap on N |
| 60 | 4 | keys left out by the cap on a bucket |
| 64 | 8 | the request's hash |
| 72 | 24 | the key field's name as requested, UTF-8, NUL-padded, cut at a character to at most 23 bytes |
| 96 | 24 | the reading field's name ("" for none), the same way |
| 120 | 4 | keyed notes whose key the builder could not hold (0 with flag bit 0) |
| 124 | 4 | the check: `BE32(SHA-256(0x00 || bytes 0-123))` |

**Buckets.** B is the least b from 0 to 16 with `keyed <= 16 << b`: about 16 keys a bucket. A key's
bucket is its top B bits (`key >> (64 - B)`; bucket 0 for every key when B is 0). `dir[b]` is the
number of keys in the buckets before b, so bucket b's keys are `keys[dir[b] .. dir[b + 1])`, and
`dir[2^B] = N`.

**Keys.** The distinct keys, in ascending order (so by bucket). A bucket keeps at most its 64
smallest keys (a lookup reads at most 512 bytes of keys), and the file at most 1,048,576 keys. The
builder takes the keys in ascending order: a key after the file's 1,048,576th is counted as over the
file's cap (`56`), else a key after its bucket's 64th as over the bucket's (`60`); the file holds the
same keys whichever way they are counted. The largest file is 8,650,884 bytes.

### Looking a word up

1. Open `<client>.idx`, or, when there is none, `<client>.idx.old` (the previous index, which a
   publication stopped between its two renames leaves: [docs/interface.md](interface.md)). When
   neither is there, try again up to 3 times, 100 ms apart, before taking the index as absent, if
   the client can run while Anki for Vita writes it (a reader can fall between the writer's steps).
   Read its 128-byte header.
2. Refuse the file unless the magic, version 1, the header's size, B <= 16, N <= 1,048,576, the
   largest bucket <= 64, the check and the size all hold, **and the request hash in the header is the
   hash of the client's own request** (the request it wrote, hashed as above). An index made for
   another request (other fields, other note types) answers another question: a client trusts it
   only when the hashes are equal. (`afv_index_lookup` skips this check when given a hash of 0:
   that is for tests only; a client always passes its own request's hash.)
3. Read `dir[b]` and `dir[b + 1]` (8 bytes at `128 + 4 b`) for the form key's bucket b. Refuse unless
   `dir[b] <= dir[b + 1] <= N` and the bucket has at most the largest bucket's keys.
4. Read the bucket's keys (at `128 + 4 (2^B + 1) + 8 dir[b]`). Refuse unless each is in bucket b and
   each is greater than the one before.
5. The pair key among them: in the collection, with that reading; else the form key: in the
   collection, a note with no reading; else not there.

Three reads, at most 648 bytes. **A refused file means "unknown"**: the client treats the word as
not known to be in the collection, never as known not to be. A missing file too. A client may also
look at the header's times (the build and the collection's modification) to say how fresh the
index is.

### Worked example

Rubi's request above, and two notes of a note type with the fields `Expression` and
`ExpressionReading`: `<b>猫</b>` / `ネコ`, and `犬` / (empty); `col.mod` 1792400000000, built at
1792400001000. The file is 152 bytes:

```
0000  41 46 56 49 4e 44 45 58 01 00 00 00 80 00 00 00
0010  02 00 00 00 00 00 00 00 02 00 00 00 01 00 00 00
0020  00 84 5d 53 a1 01 00 00 e8 87 5d 53 a1 01 00 00
0030  02 00 00 00 02 00 00 00 00 00 00 00 00 00 00 00
0040  10 81 44 40 10 e2 0c 05 45 78 70 72 65 73 73 69
0050  6f 6e 00 00 00 00 00 00 00 00 00 00 00 00 00 00
0060  45 78 70 72 65 73 73 69 6f 6e 52 65 61 64 69 6e
0070  67 00 00 00 00 00 00 00 00 00 00 00 9e 41 97 f2
0080  00 00 00 00 02 00 00 00 d5 04 52 5b fe cc 9c 71
0090  28 58 38 bf 5d fe 6e c2
```

Two keyed notes, so B = 0: one bucket, `dir = [0, 2]`. The keys are 犬's form key `719cccfe5b5204d5`
and 猫's pair key `c26efe5dbf385828`. Looked up: 猫/ねこ is in the collection with its reading, 犬
with any reading as a form, 猫/びょう is not there. `tests/docs/test_duplicate_index_doc.py`
rebuilds this example, the hashes and the keys above with the reference.

## Building it (the app)

The builder (`src/index/afv_index.h`) is pushed the collection's note types and notes, so it fits an
engine whose iteration calls back, as the rslib bridge's `rsl_notetypes_foreach` and
`rsl_notes_foreach` do. It allocates nothing: the build, its state at the start, lives in a block of
memory the app gives it. The engine's loop:

```c
AfvIndexBuild *b = afv_index_publish_begin(mem, mem_size, &params, &fs, AFV_INDEX_DIR, client);
int rc;
do {
    /* every note type: its id, name and field names joined by 0x1F; 1 when its notes are indexed */
    rsl_notetypes_foreach(ctx, notetype_fn, b);         /* notetype_fn calls afv_index_notetype */
    for (int i = 0; afv_index_indexed(b, i, &id); i++)  /* the note types it said 1 to */
        rsl_notes_foreach(ctx, id, note_fn, &state);    /* note_fn calls afv_index_note(b, id, flds, len) */
} while ((rc = afv_index_end_pass(b, 0, &stats)) == AFV_INDEX_AGAIN);
/* rc 0: published; < 0: failed, the .tmp removed. If the engine's own iteration fails: afv_index_abort(b). */
```

The note types need only be given in the first pass (later passes may give them again: a lookup).
The order of the notes does not matter. When every key fits, the first pass is the only one: the
builder sorts the keys (heapsort, in place), writes the directory and the keys in 4 KiB pieces and
the header last. When they do not fit, `afv_index_end_pass` returns `AFV_INDEX_AGAIN`: it counted
the keys by their top 8 bits in the first pass, and wants the same notes again once per run of those
256 ranges that fits: up to 257 passes in all. The file is the same as one pass's when the keyed
notes of each of the 256 ranges fit the block's key array (about (block − 22,624) / 8 notes on the
host); when one range does not fit, the file holds what fitted and says so (flag bit 0 clear, the
keys it could not hold counted in `lost`). A pass that gives another number of notes than the first
fails the build (a note changed in place is not noticed: the engine's collection does not change
during a build). With `last` set (the caller cannot give the notes again) it writes the keys it has
and says so (flag bit 0 clear, the header's count of keys it could not hold). `afv_index_begin`
builds into any sink instead of a publication; `afv_index_build` and `afv_index_publish` take the
notes from a source that is read again for each pass (the host tool and the tests).

The header counts the notes of the index's note types, so an engine that gives only those (as the
loop above does) and one that gives every note write the same file.

| memory | bytes |
| --- | ---: |
| the least, `afv_index_min_mem()`: the build's state (256 note types), two fields' copies, the output's two 4 KiB pieces, the pass plan, room for 1,024 keys | 30,816 on the host (x86-64), 30,728 on 32-bit ARM (the function gives it exactly) |
| every key in one pass, `afv_index_mem_for(keyed)` | that + 8 per key, in steps of 1,024 keys |
| an exact file in passes | the least + 8 × the keyed notes of the fullest of the 256 ranges (measured: at 500,000 notes the least gives an inexact file in 257 passes; 43,104 B an exact one) |

A block at an address not aligned to 8 bytes needs 7 bytes more than these. The build takes at most
256 note types; a 257th that the request covers fails it, and the old index stays.

A publication (`afv_index_publish_begin`, or `afv_index_publish` from a source) replaces the index
the way [docs/interface.md](interface.md) has a file that replaces one written, because the Vita's
`sceIoRename` refuses an existing name:

1. a leftover of an earlier publication is removed (a `<client>.idx.tmp`), finished
   (`<client>.idx` and `<client>.idx.old`: the `.old` goes) or undone (only the `.old`: it is renamed
   back);
2. the new index is written to `<client>.idx.tmp`, flushed, closed, read back and checked whole
   (`afv_index_check`, as a lookup would read any part of it);
3. `<client>.idx` is renamed to `<client>.idx.old`, the `.tmp` to `<client>.idx`, and the memory card
   is synced;
4. the `.old` is removed, and the card synced again.

A failure at any step removes the `.tmp` and leaves a client the old index or the new one (none only
when there was none before), never a file that does not check (`tests/index`, with every file system
call failing in turn, a publication stopped between the renames, and one the engine aborts).

## Measured

On the host (x86-64, the C builder `afv-index` built RelWithDebInfo, notes from a stream file;
2026-10-19, at this document's commit's builder). Synthetic Lapis collections of Jiten's frequency
list's words (`Word,Form` pairs of `freq_media4.csv`: 327,635 words with readings; 5 % of notes mined
twice, 10 % with HTML around the word, 5 % with the reading in katakana, 3 % without one, 3 % Basic
notes), schema 18:

| notes | keyed | keys | B | largest bucket | file | one pass: time, memory | in 256 KiB: passes, time | C = Python |
| ---: | ---: | ---: | ---: | ---: | ---: | --- | --- | --- |
| 1,000 | 978 | 961 | 6 | 25 | 8,076 B | 0.0017 s, 30,816 B | 1, 0.0017 s | yes |
| 10,000 | 9,681 | 9,478 | 10 | 20 | 80,052 B | 0.016 s, 104,544 B | 1, 0.016 s | yes |
| 100,000 | 96,906 | 95,029 | 13 | 27 | 793,132 B | 0.16 s, 800,864 B | 5, 0.77 s | yes |
| 500,000 | 484,845 | 396,350 | 15 | 33 | 3,302,004 B | 0.82 s, 3,905,632 B | 19, 14.6 s | yes |

"Memory" is the builder's whole memory (the block it is given; it allocates nothing else): the least
that holds every key in one pass, then a 256 KiB block, which gives the same file in more passes
(each of its ranges fits it at these sizes). A real-looking collection, made through Anki 26.09.3's
own backend: Rubi's `.apkg` packages (706 Lapis notes) and 3,000 more Lapis notes, uploaded to the
disposable local official sync server and fully downloaded by a second desktop (schema 18, integrity
check ok): 3,706 notes, 3,510 keys, B = 8, a 29,236 B index in 6.3 ms and 55,392 B, the reference's
bytes, and every note's word found.

A lookup on the host, the file in the page cache: 21.6-21.8 µs with its open and close; a word's two
keys 1.4 µs. On a Vita a lookup is file I/O: about 15 ms for the open and the header and about 4 ms
for each of the two reads after it, about 23 ms in all [estimate, from Rubi's measured dictionary
lookups: 15.3 ms + 3.82 ms a read]. Rubi's reader runs 14,694 Cortex-A9 instructions a lookup with
its keys (86 % SHA-256) [measured under qemu-arm with the Vita compiler's objects]. Index sizes
follow from the format: 128 + 4 (2^B + 1) + 8 N bytes.
