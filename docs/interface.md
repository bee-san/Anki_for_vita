# The file interface, version 1 (draft)

This is how another Vita app (a *client*; [Rubi](https://github.com/bee-san/Rubi_for_vita) is one)
uses Anki for Vita, through plain files on the memory card, with no network and no inter-process
calls in the client. A client can:

- hand the app new notes;
- learn what became of them;
- check offline whether a word is already in the user's collection.

Nothing here is specific to one client or one note type.

**Status: draft.** Version 1 is frozen once the app and a first client have both been built and
tested against it; issue #1 records the freeze. Until then a change keeps the number 1 and is listed
in issue #1. `tests/docs/test_interface_doc.py` checks this document's examples against its own
rules, and pins its rule sentences.

## Where

Everything is under `ux0:data/Anki_for_vita/`, `ROOT` below. The app's private files (its account,
its copy of the collection, its media, its own record of each inbox note, its logs) are in
`ROOT/private/`. They are not part of this interface, and a client never reads or writes them.

| Path | Created by | Changed or removed by | Read by |
| --- | --- | --- | --- |
| `ROOT/interface.json` | the app, at every start | the app | clients: the interface versions the installed app speaks |
| `ROOT/status.json` | the app | the app, after every sign-in, sign-out and sync | clients |
| `ROOT/inbox/<client>/<id>.json` | the client | the app removes it once the note's result is final, never before | the app |
| `ROOT/inbox/<client>/media/<name>` | the client | the client, once every note that names it has a final result | the app |
| `ROOT/inbox/<client>/notetypes/<file>` | the client | the client, once no note in its inbox names it | the app, only for a note whose note type the collection lacks |
| `ROOT/outbox/<client>/<id>.json` | the app | the app, until the result is final; then the client may remove it | the client |
| `ROOT/index/<client>.request.json` | the client | the client | the app |
| `ROOT/index/<client>.idx` | the app, after every sync that leaves the collection in step with the server | the app | the client, offline, at any time |

The app never writes into `inbox/` and never removes a client's media or note type files. A client
never writes into `outbox/` or `index/<client>.idx`. A client creates its own `inbox/<client>/`, its
`media/` and `notetypes/`, and `index/` when it asks for an index; the app creates `outbox/<client>/`.

## Names

- `<client>`: 1-32 characters of `[a-z0-9_-]`. Rubi uses `rubi`.
- `<id>`: 1-64 characters of `[a-z0-9_-]`, chosen by the client and stable. The same id is the
  same note, so handing a note in twice is harmless. Lower case only: names that differ only in
  letter case may be one file on the memory card [inference: exFAT compares names without regard to
  case; to test on a console].
- `<name>` of a media file: the name the note's fields use, 1-120 characters of `[a-z0-9._-]`, so
  that Anki stores it unchanged and the fields' references stay right (Anki 26.09.3's rslib,
  `media/files.rs`, rewrites other names: capitals, `[ ] < > : " / ? * ^ \ |`, control characters,
  unassigned code points, Windows device names, a trailing space or dot). Also:
  - it does not start or end with `.`;
  - it is not a Windows device name (`con`, `prn`, `aux`, `nul`, `com1`-`com9`, `lpt1`-`lpt9`),
    alone or before a dot;
  - it is not `thumbs.db`, which Anki never syncs.

  Names made from the file's own hash meet these rules (Rubi's are `vitajp_<32 hex digits>.jpg`).
  One name is one file: a client never reuses a name for other bytes, and a file that is already
  there with the same bytes is left as it is.
- `<file>` of a note type definition: a media name ending in `.json`.

## Files

Every JSON file of the interface (all but the media files and the binary index) is a JSON object
in valid UTF-8, at most 65,536 bytes (a note type definition at most 262,144 bytes), nested at most
64 levels. Each has `"v": 1`, except a note type definition, which is Anki's own schema-11 note type
JSON as Anki writes it and holds no `v` of this interface (a key `v` in it is Anki's to ignore). A JSON file is malformed when it is not valid UTF-8, holds a NUL (U+0000)
anywhere or a string that is not Unicode (an escaped lone surrogate such as `"\ud800"`), holds a
duplicate key in any object, or breaks its size or depth. These rules hold for every version, so the
app checks them before it reads `v`. Keys a reader does not know are ignored.

A media file is 1 byte to 8 MiB.

### Writing a file (both sides)

A new file:

1. write `<name>.tmp`, then flush it to the card (`sceIoSyncByFd`) and close it;
2. rename `<name>.tmp` to `<name>`;
3. sync the memory card (`sceIoSync`).

A file that replaces one (an outbox result, `status.json`, `interface.json`, an index and its
request): the Vita's `sceIoRename` refuses an existing destination (`SCE_ERROR_ERRNO_EEXIST`;
bee-san/Rubi_for_vita docs/one-vpk-install.md), so the writer:

1. writes `<name>.tmp`, flushes it (`sceIoSyncByFd`) and closes it;
2. removes a leftover `<name>.old`, then renames `<name>` to `<name>.old`;
3. renames `<name>.tmp` to `<name>` and syncs the memory card;
4. removes `<name>.old`.

The other side may hold one of these files open at that moment. When a rename or a removal fails,
the writer leaves the files as they are (it never removes the only copy) and tries again at its
next write. A writer that finds a leftover `<name>.tmp` or `<name>.old` first finishes or undoes
it: a `.tmp` is removed; `<name>` there, a `.old` beside it is removed; `<name>` missing, `.old` is
renamed back. A client that removes a final result removes its `.old` too.

Readers:

- ignore every `*.tmp` file;
- read `<name>`; when there is none but there is a `<name>.old`, read `<name>.old`, which holds the
  previous version (a writer stopped between steps 2 and 3 leaves it so);
- when they find neither, try again up to 3 times, 100 ms apart, before treating the file as
  absent (a reader can fall between a writer's steps 2 and 4).

A client writes a note's media files and note type file first and its `<id>.json` last, so the app
never sees a note whose files are not all there. Once it has written an inbox file, a client never
rewrites or deletes it: the app may be reading it. The interface cannot change a note: handed in
again under a new id, it is a second note (a derived GUID is new), or `exists` (the same GUID given),
or `duplicate`.

## interface.json

```json
{"v": 1, "app": "Anki for Vita", "app_version": "0.1.0", "interfaces": [1]}
```

- `app`: the app's name. `app_version`: its version.
- `interfaces`: the interface versions it reads and writes.

A client writes nothing when this file is missing (the app is not installed, or has never run), or
when `interfaces` does not list a version the client speaks. It tells the user instead.

## status.json

```json
{"v": 1, "signed_in": true, "server": "anki.example.org", "last_sync": 1792400000,
 "last_result": "ok", "pending": 3, "unknown": 0}
```

- `signed_in`: whether the app has a sync account.
- `server`: the server's host name only. Never a user name, a path or a key.
- `last_sync`: seconds UTC of the last sync that completed (`last_result` `ok`); 0 = never.
- `last_result`: one of
  - `none`: no sync has run since the account was signed in (or there is no account);
  - `ok`;
  - `error`;
  - `cancelled`;
  - `full_sync_needed` (the user has to choose a direction in the app).
- `pending`: inbox notes whose result is not final yet.
- `unknown`: inbox files the app left alone because their `v` is not one it knows (below).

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
- `guid` (optional): the note's Anki GUID, 1-32 characters from 0x21 to 0x7E.
  - Absent: the app derives one from `<client>` and `<id>`. It is base91 in Anki's alphabet (`a`-`z`,
    `A`-`Z`, `0`-`9`, then ``!#$%&()*+,-./:;<=>?@[]^_`{|}~``), most significant digit first, of the
    first 64 bits (big-endian) of the SHA-256 of `<client>:<id>`; a value of 0 gives `a`. For
    example, client `example` and id `note-1` give `` oF4?,+sN%` ``.
  - A client that also writes `.apkg` files (Rubi does) gives its own, so that a note is the same
    note whichever way it reaches Anki.
- `notetype`: how the app finds the note type.
  - By `id` (a number) when one is given and the collection has it; else by `name`, compared as
    Anki compares note type names (case-insensitively).
  - A note gives at least one of `id` and `name`, each at most 255 bytes for a name.
  - When neither is there and `definition` names a file in `inbox/<client>/notetypes/`, the app adds
    that note type to the collection. That is a new note type, which needs no full sync. The file is
    Anki's schema-11 note type JSON (`NotetypeSchema11`), and the app checks it as Anki does before
    it adds anything:
    - its `name`, and its `id` when the note gives one, equal the note's `notetype` (so the next note
      finds the type it added);
    - a standard note type (`"type": 0`); cloze note types are not taken;
    - 1-64 fields with non-empty names, unique as Anki compares them (case-insensitively); 1-32
      templates;
    - its name and its field names in the form Anki stores unchanged: in NFC, with no `"` in the name,
      and no `:`, `{`, `}` or `"` in a field name, which does not start with `#`, `/`, `^` or a space or
      end with a space;
    - the app takes the whole definition as Anki reads a schema-11 note type, except the id, the
      modification time and the sync state, which it sets: the file's id when no note type has it,
      else a new one; now; and those of a new note type.
  - The app never changes a note type the collection has.
- `deck`: a deck name of at most 1,024 bytes, with `::` between levels, compared as Anki compares
  deck names (case-insensitively). Created when the collection does not have it, with its missing
  parents, as Anki does. A filtered deck's name rejects the note.
- `fields`: Anki's field HTML, by the note type's field names, compared exactly (case-sensitively).
  - At most 64 fields.
  - A name the note type does not have rejects the note.
  - A field that is not given is empty.
  - The app stores text as Anki does: normalised to NFC (Anki's default).
- `tags` (optional): at most 32 Anki tags, each 1-100 bytes, with no space, no U+3000 (Anki's other
  tag separator), no other white space (Unicode White_Space) and no control character.
- `media` (optional): at most 32 names of files in `inbox/<client>/media/` that the fields use.
- `created`: seconds UTC, from 1136073600 (2006-01-01) to 4102444800 (2100-01-01): the note's
  creation and modification time.
- `duplicate_check` (optional): 1-4 of the note's field names. The app looks for a note of this note
  type whose listed fields equal this note's, after the normalisation of the duplicate index
  (below): the first listed field compared as an index key, the second (when there is one) as its
  reading, with katakana folded to hiragana, and any others as keys. A field over 4,096 bytes is not
  compared, so it finds no note, and neither does a first listed field that is empty once normalised.
  A listed field that is not in NFC (Anki's normal form, in which it stores the note) rejects the note. When there is a note, this one is not added, and its result is
  `duplicate`. Absent, there is no such check. The GUID check always applies.

The note gets the cards Anki makes for it, and at least one, as Anki does. Its media files go into
the collection's media and sync with it; a media file whose name the collection already has with
other bytes rejects the note, unless it is the half copy an add of this app left when it stopped,
which is replaced.

## What a sync does with the inbox

1. The app brings its collection up to date with the server: a normal sync, or the full download
   the user chose.
2. It takes the inbox's notes, each on its own:
   - a malformed file, a broken rule above, a missing media or note type file: the note is
     `rejected`, with the reason in its result;
   - a note whose GUID the collection has: `exists`;
   - a note whose `duplicate_check` finds a note, in the collection as it now is: `duplicate`;
   - otherwise the note is added: `added`.

   One bad note is only that note's rejection, and never stops a sync. A problem that is not the
   note's (the memory card, the collection) stops the sync, and every note stays where it was for
   the next one.
3. It sends the new notes: a normal sync, or the full upload the user chose.
4. It marks the sent notes' results `synced`, and removes the inbox files whose result is final.
5. It writes the duplicate indexes.

The app writes each note's result as it takes the note in step 2: `added` or `exists` with
`synced: false`, or the final `rejected` or `duplicate`, whose inbox file it removes at once. With
a full upload the user chose, step 1 is skipped (the Vita's collection replaces the server's), and
the inbox's notes go into the Vita's collection before step 3's upload.

A sync that stops between steps 2 and 3 (an error, Cancel, the power) leaves the added notes in the
Vita's collection, not yet on the server: their results stay `added` with `synced: false`, and the
next sync sends them. A note this app added keeps the result `added`; it never becomes `exists`.
The app keeps its own record of each inbox note's state in `private/`: the outbox is a report, so a
client that removes an outbox file too early loses the report, not the note.

A full download replaces the Vita's collection with the server's. The notes it added earlier but
had not sent yet are not in that copy; their inbox files are still there, so the same sync adds
them again.

## A result: `outbox/<client>/<id>.json`

```json
{"v": 1, "id": "3f2a9c41d0e8b7a65c4d3e2f1a0b9c8d", "status": "added", "synced": true,
 "note_id": 1792399207504, "time": 1792400000, "message": ""}
```

| `status` | Meaning | Final |
| --- | --- | --- |
| `added` | a new note in the Vita's collection; `synced` says whether the server has it | once `synced` |
| `exists` | a note with this GUID was in the collection already (not one this app added for this id) | once `synced` |
| `duplicate` | not added: `duplicate_check` found a note | yes |
| `rejected` | not added: the file, its note type, a field or a media file is wrong; `message` says which | yes |

- `id`: the note's id.
- `synced`: whether the server has the note; always `false` for `duplicate` and `rejected`.
- `note_id`: the note's id in the collection; for `duplicate`, the id of the note it duplicates; 0
  for `rejected`.
- `time`: seconds UTC when the app wrote the result.
- `message`: for `rejected`, a short English sentence naming the rule (never a field's value);
  otherwise empty.

The app replaces a result at each sync until it is final, and then no more. Once a result is final
the app removes the inbox file, and an inbox file whose result is already final is removed, never
taken again. The client may remove a final result. The app decides by GUID: a note the user deleted
in Anki is added again when a client hands it in again under a new id, so a client that wants a note
only once hands it in only once.

## The duplicate index: `index/<client>.request.json` and `index/<client>.idx`

A client asks once, and again whenever it wants other fields:

```json
{"v": 1, "notetypes": ["Lapis"], "key": "Expression", "reading": "ExpressionReading"}
```

- `notetypes`: the note types to index, by name. Empty: every note type that has a `key` field.
  The app serves at most 64 requests (clients).
- `key`: a field name.
- `reading` (optional): a second field paired with `key`.

After every sync that leaves the collection in step with the server, the app writes
`index/<client>.idx`. Each note of those note types gives it one key:

- when `reading` is given and the note's reading is not empty, the pair (key, reading), normalised;
- otherwise the `key` field's text, normalised.

So a client looks a word up with its reading: a form looked up alone does not find the notes that
have one.

The binary format and the normalisation are specified exactly in `docs/duplicate-index.md`, with a
reference implementation in Python, so that a client's reader can be written and tested on its own.
That document comes with the index's pull request (branch `feat/dup-index`); until it is part of
this interface, the index section here is a summary:

- a versioned header with the request's hash, the collection's modification time and the build
  time;
- a bucket directory;
- sorted 64-bit key hashes;
- the normalisation: HTML removed, entities decoded, whitespace trimmed, `漢字[かんじ]` ruby reduced
  to its base text, full-width ASCII folded, katakana folded to hiragana in readings.

A client trusts an index only when the request hash in its header is that of the client's own
request. A missing, older, foreign or damaged index means "unknown", never "not there".

## Versions

Every file says `"v"`, and `interface.json` lists the versions the app speaks.

- A later version may add keys, which a version-1 reader ignores.
- A change that a version-1 reader would misread gets a new number.
- The app keeps reading version-1 inbox files.
- **An unknown `v`:**
  - the app leaves an inbox file with a `v` it does not know where it is, unprocessed and unchanged;
    it counts it in `status.json`'s `unknown`, and its Inbox screen tells the user to update the
    app. It writes no index for a request with a `v` it does not know;
  - a client treats an outbox, status or index file with a `v` it does not know as absent, and an
    `interface.json` with a `v` it does not know as an app it cannot use.

## Security

The interface is not a privilege boundary between apps. On a console with homebrew, any app can
read and write `ux0:data/`, so any app can:

- write into any client's inbox, and take ids a client will use later (that client's notes then come
  out `exists`);
- remove or rewrite a client's outbox files and index request;
- read `ROOT/private/`, the host key and the collection included.

What the app guarantees is that a file it reads cannot hurt it or reach beyond the interface:

- every name is checked against the rules above before it touches a path;
- every file's size, encoding and limits are checked before its contents are used;
- a bad note is that note's rejection, nothing more.

What a client learns:

- `status.json` gives the server's host name only.
- Outbox messages name rules, never field values.
- An index holds 64-bit hashes of the key fields of the note types a request names, or of every
  note type with the key field. So any app can test whether a word is in the collection. On a
  single-user console, where any app can read the collection itself, that reveals nothing more.
