# The file interface, version 1 (draft)

This is how another Vita app (a *client*; [Rubi](https://github.com/bee-san/Rubi_for_vita) is one)
uses Anki for Vita, through plain files on the memory card, with no network and no inter-process
calls in the client. A client can:

- hand the app new notes;
- learn what became of them;
- check offline whether a word is already in the user's collection.

Nothing here is specific to one client or one note type.

**Status: draft.** Version 1 is frozen once the app and a first client have both been built and
tested against it. Until then it may change, and the changes are listed in issue #1.
`tests/docs/test_interface_doc.py` checks that this document's examples agree with its own rules.

## Where

Everything is under `ux0:data/Anki_for_vita/`, `ROOT` below. The app's private files (its account,
its copy of the collection, its media, its logs) are in `ROOT/private/`. They are not part of this
interface, and a client never reads or writes them.

| Path | Written by | Read by |
| --- | --- | --- |
| `ROOT/interface.json` | the app, at every start | clients: the interface versions the installed app speaks |
| `ROOT/status.json` | the app, after every sign-in, sign-out and sync | clients: is an account set up, when did the last sync end, how |
| `ROOT/inbox/<client>/<id>.json` | the client | the app, at the start of every sync |
| `ROOT/inbox/<client>/media/<name>` | the client | the app |
| `ROOT/inbox/<client>/notetypes/<file>.json` | the client | the app, only for a note whose note type the collection lacks |
| `ROOT/outbox/<client>/<id>.json` | the app | the client, which may delete it once it has read it |
| `ROOT/index/<client>.request.json` | the client | the app |
| `ROOT/index/<client>.idx` | the app, after every sync that leaves the collection in step with the server | the client, offline, at any time |

Names:

- `<client>`: 1-32 characters of `[a-z0-9_-]`. Rubi uses `rubi`.
- `<id>`: 1-64 characters of `[a-z0-9_-]`, chosen by the client and stable. The same id is the
  same note, so handing a note in twice is harmless. Lower case only: names that differ only in
  letter case may be one file on the memory card.
- `<name>` of a media file: the name the note's fields use. It must be a name that Anki stores as
  it is, so the fields' references stay right; Anki 26.09.3's rslib (`media/files.rs`:
  `normalize_filename`, `add_data_to_folder_uniquely`) changes any other. Rules:
  - lower case: Anki stores a new file whose name has capitals under the lowercased name;
  - at most 120 bytes of UTF-8, in NFC;
  - none of `[ ] < > : " / ? * ^ \ |`, no control character, no no-break space (U+00A0) and
    no unassigned code point: Anki removes or replaces them;
  - not a Windows device name (`con`, `prn`, `aux`, `nul`, `com1`-`com9`, `lpt1`-`lpt9`), alone or
    before a dot, and not ending in a space or a dot: Anki appends `_` to those;
  - not `thumbs.db` or `.ds_store`, which Anki never syncs.

  The app rejects a note that names a media file not in that form. Names of `[a-z0-9_.-]` made
  from the file's own hash (Rubi's are `vitajp_<32 hex digits>.jpg`) meet every rule.
  - One name is one file. A client never reuses a name for other bytes; names made from the
    file's own hash avoid that.
- `<file>` of a note type: like a media name, ending in `.json`.

Every JSON file is UTF-8, has `"v": 1`, and holds at most 64 KiB (a note type definition at most
256 KiB). Keys a reader does not know are ignored.

## Writing a file (both sides)

A new file: write `<name>.tmp`, flush and close it, rename it to `<name>`, then sync the memory card
(`sceIoSync`).

A file that replaces one (the outbox's results, `status.json`, `interface.json`, an index and its
request): the Vita's `sceIoRename` refuses an existing destination (`SCE_ERROR_ERRNO_EEXIST`;
bee-san/Rubi_for_vita docs/one-vpk-install.md), so the writer:

1. writes `<name>.tmp`, flushes and closes it;
2. removes a leftover `<name>.old`, then renames `<name>` to `<name>.old`;
3. renames `<name>.tmp` to `<name>` and syncs the memory card;
4. removes `<name>.old`.

A reader ignores every `*.tmp` file. When it finds no `<name>` but a `<name>.old`, it reads
`<name>.old`, which holds the previous version: a writer stopped between steps 2 and 3 leaves it so.
The writer finishes or undoes such a leftover before it writes the file again.

A client writes a note's media files and note type file first and its `<id>.json` last, so the app
never sees a note whose files are not all there. Once it has written an inbox file, a client never
rewrites or deletes it: the app may be reading it. To change a note, it hands it in again under a
new id.

## interface.json

```json
{"v": 1, "app": "Anki for Vita", "app_version": "0.1.0", "interfaces": [1]}
```

A client writes nothing when this file is missing (the app is not installed, or has never run), or
when `interfaces` does not list a version the client speaks. It tells the user instead.

## status.json

```json
{"v": 1, "signed_in": true, "server": "anki.example.org", "last_sync": 1792400000,
 "last_result": "ok", "pending": 3}
```

- `last_sync`: seconds UTC of the last sync that ended without an error; 0 = never.
- `last_result`: one of
  - `ok`;
  - `error`;
  - `cancelled`;
  - `full_sync_needed` (the user has to choose a direction in the app).
- `pending`: the inbox notes whose result is not final yet.
- `server`: a host name only. Never a user name, a path or a key.

## A note: `inbox/<client>/<id>.json`

```json
{
  "v": 1,
  "id": "3f2a9c41d0e8b7a65c4d3e2f1a0b9c8d",
  "guid": "Gq#d0`Zp1k",
  "notetype": {"name": "Lapis", "id": 1667218449922, "definition": "lapis-1.7.0.json"},
  "deck": "Mining::Games",
  "fields": {"Expression": "一緒", "ExpressionReading": "いっしょ",
             "Picture": "<img src=\"shot_9f0c2e41.jpg\">"},
  "tags": ["vita"],
  "media": ["shot_9f0c2e41.jpg"],
  "created": 1792399207,
  "duplicate_check": {"fields": ["Expression", "ExpressionReading"]}
}
```

The smallest note, with its GUID derived:

```json
{"v": 1, "id": "note-1", "notetype": {"name": "Basic"}, "deck": "Default",
 "fields": {"Front": "犬", "Back": "dog"}, "created": 1792399207}
```

The keys:

- `id`: the file name's `<id>`.
- `guid` (optional): the note's Anki GUID, at most 32 characters of printable ASCII.
  - Absent: the app derives one from `<client>` and `<id>`: base91 in Anki's alphabet
    (`a`-`z`, `A`-`Z`, `0`-`9`, then ``!#$%&()*+,-./:;<=>?@[]^_`{|}~``), most significant digit
    first, of the first 64 bits (big-endian) of the SHA-256 of `<client>:<id>`. For example, client
    `example` and id `note-1` give `` oF4?,+sN%` ``.
  - A client that also writes `.apkg` files (Rubi does) gives its own, so that a note is the same
    note whichever way it reaches Anki.
- `notetype`: how the app finds the note type.
  - It looks by `id` (a number) when one is given and the collection has it, else by `name`.
  - When neither is there and `definition` names a file in `inbox/<client>/notetypes/` (Anki's
    schema-11 note type JSON, `NotetypeSchema11`), the app adds that note type to the collection.
    That is a new note type, which needs no full sync.
  - The app never changes a note type the collection has.
- `deck`: a deck name, with `::` between subdecks. Created when the collection does not have it.
- `fields`: Anki's field HTML, by the note type's field names.
  - A name the note type does not have rejects the note.
  - A field that is not given is empty.
- `tags` (optional): Anki tags, without spaces.
- `media` (optional): the files in `inbox/<client>/media/` that the fields use.
- `created`: seconds UTC: the note's creation and modification time.
- `duplicate_check` (optional): makes the app check the collection for a note of this note type
  whose listed fields equal this note's, compared as the duplicate index compares them (below).
  - When there is one, the note is not added, and its result is `duplicate`.
  - Absent, there is no such check. The GUID check always applies.

The app adds a note's media files to the collection's media and syncs them with it. A media file
whose name the collection's media already have with other bytes rejects the note.

## A result: `outbox/<client>/<id>.json`

```json
{"v": 1, "id": "3f2a9c41d0e8b7a65c4d3e2f1a0b9c8d", "status": "added", "synced": true,
 "note_id": 1792399207504, "time": 1792400000, "message": ""}
```

| `status` | Meaning | Final |
| --- | --- | --- |
| `added` | a new note in the Vita's collection; `synced` says whether the server has it | once `synced` |
| `exists` | a note with this GUID was in the collection already | once `synced` |
| `duplicate` | not added: `duplicate_check` found a note | yes |
| `rejected` | not added: the file, its note type, a field or a media file is wrong; `message` says which | yes |

**Removal.** The app removes `inbox/<client>/<id>.json` once the note's result is final, and never
before. It removes the note's media files too, when no other note of the inbox names them. Until
the server has a note, its inbox file stays: a full download that replaces the Vita's collection
then adds it again. The app updates the outbox file at each sync until the result is final, and
then no more.

**Deciding.** The app decides by GUID. A note the user deleted in Anki is added again when a client
hands it in again, so a client that wants it only once hands it in only once.

## The duplicate index: `index/<client>.request.json` and `index/<client>.idx`

A client asks once, and again whenever it wants other fields:

```json
{"v": 1, "notetypes": ["Lapis"], "key": "Expression", "reading": "ExpressionReading"}
```

- `notetypes`: the note types to index, by name. Empty: every note type that has a `key` field.
- `reading` (optional): a second field paired with `key`.

After every sync that leaves the collection in step with the server, the app writes
`index/<client>.idx`. For each note of those note types it holds:

- the `key` field's text, normalised;
- when `reading` is given and the note's reading is not empty, the pair (key, reading).

[docs/duplicate-index.md](duplicate-index.md) specifies the binary format exactly, with a
reference implementation in Python, so a client's reader can be written and tested on its own:

- a versioned header with the request's hash, the collection's modification time and the build
  time;
- a bucket directory;
- sorted 64-bit key hashes.

It specifies the normalisation the same way: HTML removed, entities decoded, whitespace trimmed,
`漢字[かんじ]` ruby reduced to its base text, full-width ASCII folded, katakana folded to hiragana
in readings.

A missing, older or damaged index means "unknown", never "not there".

## Versions

Every file says `"v": 1`, and `interface.json` lists the versions the app speaks.

- A later version may add keys, which a version-1 reader ignores.
- A change that a version-1 reader would misread gets a new number.
- The app keeps reading version-1 inbox files.
