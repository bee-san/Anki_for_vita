# The engine: `src/core/engine.h`

The app's sync engine is two layers:

- **the bridge**, Anki's own rslib behind a C ABI (`engine/rslib/`, [engine-rslib.md](engine-rslib.md)), which
  syncs the collection and its media;
- **the C layer** (`src/core/`), which the app's screens call through `engine.h`. It keeps the account, runs a
  sync, takes the file interface's inbox ([interface.md](interface.md)), writes the outbox, `status.json` and
  `interface.json`, and writes the duplicate indexes ([duplicate-index.md](duplicate-index.md)).

`engine.h` includes only `<stddef.h>`, `<stdint.h>`, `arena.h`, `errors.h` and `fs.h`, so a screen compiles
without the bridge's header.

## The API

| Call | What it does |
| --- | --- |
| `afv_engine_start(&platform)` | Once. The platform is ROOT, its file calls (`AfvFs`: `afv_fs_posix`, `afv_vita_fs`), the log, the clock and the network start (`afv_vita_net_start`). Writes `interface.json`. |
| `afv_sync_account_load` | The account as the Account screen shows it (never the host key), and whether the extra-roots pin holds. |
| `afv_sync_sign_in`, `afv_sync_sign_in_trusting` | The password goes to `/sync/hostKey` once and is wiped. Only the endpoint, the user name and the host key are kept, in `private/account.json`, plus the extra-roots pin (below). |
| `afv_sync_sign_out` | Removes `account.json` and every other `account.json*` copy in `private/`. The collection stays. |
| `afv_account_read`, `afv_account_write`, `afv_account_remove`, `afv_endpoint_host` (`account.h`) | The account file's one reader and writer (bridge-free, so the app's engine stand-in uses them too). The read is strict and bounded; writes follow the `.old` rule; the host name is the one the pin matches. |
| `afv_sync_extra_roots_info`, `afv_sync_trust` | The extra-roots file for the Account screen; the pin on or off. |
| `afv_sync_run(arena, mode, ui, &result)` | One sync: `AFV_SYNC_NORMAL`, or after the user's choice `AFV_SYNC_FULL_DOWNLOAD` or `AFV_SYNC_FULL_UPLOAD`. The arena holds at least `afv_sync_arena_bytes()`. `ui` reports stages and can stop the sync (`AFV_E_CANCELLED`). |
| `afv_sync_stats` | The last run's peaks: the arena's, the bridge's heap and SQLite's. |

Every call returns 0 or an `AFV_E_*` code (`errors.h`), with a sentence for the screen in the result or `msg`.

## A sync

AnkiDroid's `Sync.kt` is the reference for the flow; no code is taken from it.

1. A normal sync, media after the collection (`rsl_sync`, `RSL_SYNC_MEDIA`). It brings the collection up to
   date before anything changes it.
   - When the server needs a full sync, the outcome is `AFV_SYNC_FULL_REQUIRED`, with `upload_ok` and
     `download_ok`. The user chooses, and the next run is a full download or upload (`rsl_full_sync`); rslib
     refuses a direction it would not offer, such as an empty collection over the server's.
   - A chosen full upload skips the normal sync. The engine still asks the server first, so `upload_ok`
     describes the collection before the inbox. It then takes the inbox into the Vita's collection
     (step 2), and the upload sends it (step 3). The inbox never makes an upload possible that was not.
   - A refused host key (`RSL_E_AUTH`) signs out: the user is asked to sign in again.
   - A `new_endpoint` from the server is stored. When its host is not the pinned one, the pin is dropped.
2. The inbox, into the collection the server has just given. GUIDs and `duplicate_check` are checked against
   that fresh copy.
   - The inbox is never taken before a sync succeeded. So a new or stale collection is never made non-empty,
     and rslib never offers it as an upload over the server's (`meta.rs`: `upload_ok = !local.empty ||
     remote.empty`).
3. A second normal sync sends what the inbox changed. It is skipped when `col.mod` did not move
   (`rsl_collection_info`).
4. The results: added and exists become final (`synced: true`) only after a sync's own success. Usn is never
   used: rslib clears the pending usns before a full upload is accepted.
5. The duplicate indexes, for every `index/<client>.request.json` (`src/core/index_rslib.c`).
   - The collection is pushed to `feat/dup-index`'s builder: `rsl_notetypes_foreach`, then
     `rsl_notes_foreach` for each note type the index takes, pass by pass.
   - Each index is published by the `.old` rule.
   - A failure is logged and leaves the client its old index. It never fails the sync.
6. `status.json`.

**A full download needs no backup.** The inbox files stay until their result is final. A download that
replaces the collection loses no note the server did not have yet: the same sync adds it again from the
inbox (step 2).

## The file interface

`src/core/inbox.c` follows [interface.md](interface.md). It holds a few things of its own:

- **Names** (`names.c`):
  - a client is 1-32 of `[a-z0-9_-]`, an id 1-64;
  - a media or note type file name is 1-120 of `[a-z0-9._-]`, with no dot first or last, no Windows device
    name and not `thumbs.db`.

  A rejection names the rule it broke, never the name.
- **Malformed files**: not UTF-8, a NUL anywhere, a key twice in any object, depth over 64 or over the size.
  Any of these rejects the note.
- **A later `v`** leaves the file in place. It is counted in `status.json`'s `unknown`, not in `pending`.
- **Definitions**: checked before rslib sees them, so that a note type the app cannot use is never added.
  A definition must be:
  - a standard note type (`"type": 0`);
  - named as the note names its note type (and with its id, when the note gives one);
  - 1-64 fields, their names unique under Unicode full case folding;
  - 1-32 templates.

  rslib's `prepare_for_update` (Anki 26.09.3) would change the name of a definition that is not in the form
  it keeps. It makes field names unique by appending `+` to a name equal to an earlier one under
  unicase 2.6.0's UniCase (full case folding, Unicode 12.1). It removes `:`, `{`, `}` and `"`, and trims
  spaces and a leading `#`, `/` or `^`. It also NFC-normalises names. A note naming the original fields
  would then be rejected, and the note type would stay. So the engine refuses such a definition before
  anything is added:
  - field names equal under full case folding (`src/core/casefold.h`, Unicode 15.0, a superset of 12.1's);
  - names rslib would change. NFC is tested with the full NFC quick-check table, `src/core/nfc_qc.h`:
    the 1,183 code points (Unicode 15.0) that NFC changes on their own or may compose. A
    `duplicate_check` field holding one rejects the note, since it could never equal the NFC text Anki
    stores.

  rslib keeps the file's id unless one of the collection's note types has it. It sets the modification time
  and marks the note type for the next normal sync.
- **The app's own record** of each note is `private/inbox/<client>/<id>.json`. It is written before the
  outbox copy, and later syncs decide by it, never by the outbox. A client that removes an outbox file early
  loses the report, not the note.
- **The add journal.** Before a batch's adds, `private/inbox/<client>/.adding.json` lists their ids. It goes
  once their records are written.
  - A run that stopped in between leaves it. The next run then reports a note whose GUID it finds as
    `added`, not `exists`, when the note's id is one the app's own add gives:
    - the first free id from `created * 1000` on (the bridge's add, id included, is one transaction since
      exp/engine-rslib 7d5715c);
    - or an id at or after the journal's time: what a bridge before 7d5715c left when a stop came between
      its add and its retiming.
  - A note the app added never becomes `exists`.
- **Media files** stay in the inbox: they are the client's. A media name the collection has with other bytes
  rejects the note (`rsl_media_status`). rslib stores names of `[a-z0-9._-]` unchanged, and the engine
  checks that `rsl_add_media`'s final name is the name asked for.
- **One bad note** is only that note's rejection. A problem that is not the note's stops the sync, and every
  note stays where it was:
  - the card, the collection, memory, or the bridge refusing a call.
- **Readers** of a file another program replaces (an index request) try again 3 times, 100 ms apart, when
  neither the file nor its `.old` is there.

## Memory

| What | Bytes | Source |
| --- | --- | --- |
| The C layer's arena (`afv_sync_arena_bytes`) | 12 MiB | `engine.c`: the inbox's batches, kept under `HEADROOM`, and the index build. |
| `HEADROOM`, within the arena | 9.25 MiB | One media file (≤ 8 MiB, read whole to compare and add), one definition (≤ 256 KiB) and 1 MiB for the duplicate pass and a result. |
| The bridge's heap (newlib's malloc), beside the arena | about 8 MiB at 50,000 notes (`AFV_BRIDGE_HEAP_ESTIMATE`) | Host-measured at 7.56 MiB at 50,000 notes with `sqlite_cache_kib` 2048 and `sqlite_soft_heap_kib` 4096 (the bridge's `vita-abi2/README.txt`, `engine/rslib/tests/ram.sh`). |
| SceNet's pool | 256 KiB, static | `src/vita/vita_net.h`: the bridge's Vita driver's value [estimate: not measured on a console]. |
| The index build | what one pass needs for the collection's notes (`afv_index_mem_for`), within the arena | A build that does not fit takes more passes (a range of keys a pass). |

**Media files grow the bridge's heap.** rslib holds a media file whole, in the server's zip and
extracted, so the heap needs about 2.1 times the largest file on top of the figures above. The engine
audit measured this on the host (8345f73, `heapcount.so`):

| A media file | The bridge's Rust heap | All malloc'd bytes |
| --- | --- | --- |
| an inbox file at its 8 MiB cap (4 such notes) | 18.7 MB | 23.5 MB |
| a 20 MiB desktop file, downloaded | 43.6 MB | 43.9 MB |
| a 30 MiB desktop file, downloaded | 64.6 MB | 64.9 MB |

- The inbox's 8 MiB cap (`AFV_INBOX_MEDIA_MAX`) keeps an inbox note's file under about 19 MB of heap,
  with the arena: within AGENTS.md's 64 MiB.
- A desktop file is the server's. Up to AGENTS.md's 20 MB of media it fits. A larger one, a video of
  30 MiB for example, needs more than 64 MiB [measured on the host], and more than the 48 MiB newlib heap
  `feat/app-ui` gives [inference, not run on a console].
- Capping or streaming a media download is the bridge's (PR #4). Until it lands, the cap is rslib's own
  100 MiB per file.

The base figures add to about 20.3 MiB: the 12 MiB arena, the 8 MiB bridge heap and the 256 KiB SceNet
pool. The largest media file's term comes on top [estimate: the sum, not measured together on a
console]. The app's own heap and stacks are the app's (`feat/app-ui`).

**Host-measured** (`tests/engine/measure.sh`, x86-64, loopback, CI's container, the 2026-10-19 run). The
desktop had 50,000 notes and 20 MB of media in 340 files. The Vita took an inbox of 200 notes, 100 of them
with a 100 KB file, and an index request. Each figure is the call's own peak:

| Call | Time | Arena | Bridge heap (Rust) | All malloc'd bytes | Peak RSS |
| --- | --- | --- | --- | --- | --- |
| The full download with media, the inbox, the send, the index | 10.0 s | 481,617 B | 6,048,569 B | 11,404,136 B | 32,648 KiB |
| A normal sync with 20 new desktop notes, and the index | 0.32 s | 432,304 B | 1,952,020 B | 7,845,072 B | 25,212 KiB |

"All malloc'd bytes" is what `engine/rslib/driver/heapcount.so` counted: the bridge's Rust, SQLite, zstd,
rustls and libc. RSS also counts the binary's pages and the stacks.

**The Vita build** (CI's engine-vita job at feat/engine 54ad8e6, VitaSDK 2026.08, `-Os`, before
`--gc-sections`). The bridge was built in the job: 14,715,356 B, sha256 `ad4c335c…2071`, the same bytes
as the bridge's own reproducible build of exp/engine-rslib 7d5715c.
- the C layer's objects, the index included, are 41,896 B of text;
- the smoke SELF with the bridge is `eboot.bin` 2,898,301 B;
- its static memory is 13,149,588 B of bss: the 12 MiB arena, the 256 KiB SceNet pool and the bridge's own.

## Caps

| Cap | Value | Where |
| --- | --- | --- |
| A note's file | 64 KiB | interface.md |
| A definition | 256 KiB | interface.md |
| A media file | 8 MiB | `AFV_INBOX_MEDIA_MAX`; over it, the note is rejected |
| A batch | 128 notes, or less when the arena's free space drops under `HEADROOM` | `AFV_INBOX_BATCH` |
| Per note | 64 fields; 32 media; 32 tags of 1-100 bytes; 1-4 `duplicate_check` fields; `created` from 2006-01-01 to 2100-01-01 | interface.md |
| A `duplicate_check` field | longer than 4096 bytes never matches | `AFV_INDEX_FIELD_MAX` |
| The extra-roots file | 64 KiB | `AFV_EXTRA_ROOTS_MAX` |
| Index requests in one sync | 64 | `index_rslib.c`; the rest wait for the next sync, and are logged |

## Security

These rules follow AGENTS.md's Security section.

**HTTPS, verified by rustls in the bridge.** Mozilla's roots are compiled in.

**The extra-roots file** (`private/extra_roots.pem`) is a self-hosted server's own CA. It is never trusted
because it is there.
- The Account screen shows the file's first certificate: its subject and SHA-256 fingerprint
  (`afv_sync_extra_roots_info`).
- When the user confirms it for one server, `account.json` pins the file's SHA-256 and that server's host
  name.
- The bridge gets the file only:
  - for that host;
  - never for AnkiWeb (`afv_host_is_ankiweb`: `ankiweb.net` and every name under it);
  - and only while the file's SHA-256 is the pinned one.
- A changed file is refused until the user confirms it again.
- The engine reads the file once, checks those bytes against the pin and hands the bridge the same bytes
  (`rsl_config.extra_ca_pem_data`, afv_rslib 0.2.2). The bridge never reads the file again, so no other
  app can swap it between the check and its use.
- The bridge trusts the file for the pinned host name only (`rsl_config.extra_ca_host`, afv_rslib 0.2.1).
  A server that moves the account to another host during a sync gets Mozilla's roots there, and the
  engine then drops the pin.

**What is never written.** No log line, outbox file or `status.json` holds:
- a password, a host key or a user name;
- a field, or a media or note type file name.

The bridge's messages name no file (`rsl_last_error`).

## Tests

**`tests/unit/test_core.c`**: C, under ASan and UBSan. It checks:
- names and JSON limits;
- the `.old` rule on the host's file system (whose rename refuses an existing name, as `sceIoRename` does);
- the inbox and outbox over a fake store: every rejection, duplicates, the journal, the records, a later
  `v`;
- the extra-roots reader and the AnkiWeb rule.

**`tests/engine/test_engine.py`**: the engine at its interfaces, through the host CLI `afv-sync`. It runs
against `tests/infra`'s local official sync server, with `refclient.py` as the desktop. It checks:
- accounts, and the pin;
- two clients' inboxes, with every rejection and hostile names;
- the desktop's dump;
- a full download re-adding;
- a sync cut at every request (`--drop-after-requests N`, N = 1, 2, … until one completes);
- SIGKILLs at random times;
- the duplicate index, byte for byte against `tools/afv_index.py`;
- no secret in any report.

**CI jobs:**
- `ci/jobs/engine-host.sh` builds the bridge and the C layer and runs both suites.
- `ci/jobs/engine-vita.sh` links the C layer and the bridge into a smoke SELF (`vita/build.sh`) and runs the
  bridge's Vita checks: the only network libraries imported are SceNet and SceNetCtl.

## Not verified

- Nothing here has run on a console, and Vita3K is not evidence. Not measured on a console:
  - sceIo (`src/vita/vita_fs.c`) and SceNet's pool;
  - the stacks, the speed, and the heap.
- Every interface test ran on the host file system. `fs_posix.c` emulates `sceIoRename`'s refusal of an
  existing name with a stat check.
- The kill tests stop the C layer at each of its own file-system steps (`AFV_KILL_AT`). The bridge's
  SQLite and media writes are not kill points of theirs; the bridge's suite has its own.
- A filtered deck's refusal awaits the bridge's `RSL_E_ARG` from `rsl_add_note`. Until then it is tested
  against the unit tests' fake store only.
- NFC is tested with Python's Unicode 15.0 tables. These are a superset of rslib's, but they are not
  compared with rslib's normaliser.
- The bridge's heap for a large media file (above) waits on the bridge's media cap.
- A redirect that moves the account to another host was tested at the C layer only
  (`afv_account_follow`). The test infra has no redirecting server, and the bridge's suite runs a real 308.
