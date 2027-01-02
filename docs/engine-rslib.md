# The rslib engine: Anki's own sync engine behind a small C ABI

Anki for Vita syncs with Anki's own Rust library, rslib (Anki 26.09.3, commit `29bb700b`), behind
the C ABI in [`engine/rslib/bridge/include/afv_rslib.h`](../engine/rslib/bridge/include/afv_rslib.h)
(ABI 2). Issue #1 chose it (decision of 2026-10-19). The C layer above it implements the file
interface ([docs/interface.md](interface.md)); this page is the bridge's.

- `engine/rslib/bridge/`: the bridge (Rust, staticlib `afv_rslib`) and the Vita's SQLite VFS
  (`csrc/sqlite_vfs.c`).
- `engine/rslib/patches/`: the patches to Anki and to ring. `engine/rslib/Cargo.lock`: Anki's lock
  plus the bridge.
- `engine/rslib/build.sh`: every build and test from a fresh checkout (`setup host host-vfs
  host-asan unit vita vita-link check-vita test ram licences`). `engine/rslib/ci/`: the pinned toolchain, the
  prefetch for CI images, the Vita checks.
- CI: `ci/jobs/rslib-host.sh` (three host builds, one with the C code under ASan and UBSan, the
  bridge's unit tests, and the suite with each build against tests/infra's local server)
  and `ci/jobs/rslib-vita.sh` (the Vita library and test SELF, built twice, and its checks). Both
  run with no network: their images hold the toolchain and every download.

Nothing here has run on a console (hardware is paused). Host figures are measured on x86_64;
every Vita figure is a linked size or an estimate, marked as such.

## The ABI

Every call blocks its thread until it is done. One `rsl_ctx` serves one thread at a time: a call
made on a busy context (from inside a callback, or from a second thread) returns `RSL_E_STATE` and
does nothing. A callback never calls the bridge: since 0.2.3 any call from inside one, on any
context, returns `RSL_E_STATE` (tokio cannot start a runtime inside a running one, and would abort
the process). Strings are UTF-8; a note's fields and a note type's field names are joined by 0x1F,
as Anki stores them. Results are `RSL_OK` (0) or a negative `RSL_E_*` code, with a message from
`rsl_last_error` that never holds the password, the host key or a file name. No panic crosses the
ABI: the Vita profiles build with `panic = "abort"`, and on the host every entry point is an
`extern "C"` function, at whose boundary Rust aborts an unwinding panic (since Rust 1.81).

| Call | What |
| --- | --- |
| `rsl_new(config)`, `rsl_free` | the runtime and the TLS client: an extra root (a PEM file, or since 0.2.2 its bytes; one certificate since 0.2.3) and the one host name it is for, built-in roots on or off, I/O timeout, SQLite page cache and soft heap limit |
| `rsl_open(col, media_dir, media_db)`, `rsl_close` | a collection (made when missing) and its media |
| `rsl_login(endpoint, user, password)` → hkey | `/sync/hostKey`; the password is not kept |
| `rsl_sync(auth, flags)` → `NO_CHANGES`, `NORMAL_DONE`, `FULL_REQUIRED` with `upload_ok`/`download_ok`; `new_endpoint`, `server_message` | a normal sync, then media with `RSL_SYNC_MEDIA` |
| `rsl_full_sync(auth, upload, flags)` | asks the server first (rslib's own check) and refuses a direction rslib would not offer: an empty collection is never uploaded over the server's |
| `rsl_media_sync(auth)` | media only |
| `rsl_add_note(note, flags)` → note id, duplicate | note type by `notetype_id`, else by name; deck by name (made when missing; a filtered deck's name is refused, `RSL_E_ARG`, since 0.2.3); the GUID looked up through a temporary index (`afv_guid_lookup`: Anki's schema has none on `notes.guid`, so a lookup read the whole table, 13 ms at 50,000 notes on the host), made at the first add with a GUID and dropped before any sync, at close and at open, so no full upload carries it; fields in the note type's order; tags; GUID (a note whose GUID is there is not added again: `RSL_DUP_GUID`); `created` (seconds) gives the note id `created × 1000` (the next free one) and its modification time; optionally rslib's first-field duplicate check. One transaction: a stop at any point leaves the note with its final id, or nothing of the call |
| `rsl_add_media(name, bytes)` → final name | through rslib's media manager, which stores a name in Anki's normal form and renames a different file under a name in use. Since 0.2.3 written to a temporary file beside the media folder, synced, then renamed: a stop or a full card leaves the whole file or nothing under its name |
| `rsl_notetype_find(id, name)` → id, field names, count | by id when the collection has it, else by name (case-insensitive, as Anki) |
| `rsl_notetype_get(id)` → kind (standard, cloze), fields, card types, sort field, mtime, usn | |
| `rsl_notetypes_foreach(fn)` | every note type, in id order |
| `rsl_notetype_add_schema11(json)` → id | a NEW note type from Anki's schema-11 JSON (at most 256 KiB), its id kept when free; never changes an existing one; refused (`RSL_E_ARG`) when rslib refuses it. It goes to the server by the next normal sync, with no full sync |
| `rsl_notes_foreach(notetype_id, fn)` | every note (of one note type, or all), in id order: id, GUID, fields. One row in memory at a time; a nonzero return stops it (`RSL_E_CANCELLED`) |
| `rsl_media_status(name, bytes)` → `ABSENT`, `SAME`, `DIFFERENT`; `rsl_media_sha1(name)` | the file the media folder has under a name, looked up as `rsl_add_media` would |
| `rsl_media_registered(name)` (0.2.3) | whether the media database has that file: a file it lacks was not added through rslib (a copy from before 0.2.3's atomic write, or another app's) |
| `rsl_tls_probe(host, port)` → leaf subject, issuer, dates, TLS version (0.2.3) | a TLS handshake only, no HTTP request and no account, with the context's roots and the host name checked: `OK`, `NETWORK`, `TLS` or `CLOCK`; the server's certificate is described even when refused (the self-test page) |
| `rsl_builtin_roots` → count, SHA-256 (0.2.3) | the compiled-in roots and a pin over them (for each in order: subject, public key, name constraints, each as a 4-byte length and DER) |
| `rsl_collection_info` → `col.mod` (ms), `col.usn` | |
| `rsl_get_counts` | notes, cards, revlog, graves, decks, note types |

**Progress and cancel.** The callback runs on the calling thread, every 100 ms while a call waits
on the network or a file, and at once when a long synchronous step starts (`RSL_PROGRESS_STEP`: a
full download's integrity check of the new file, a full upload's VACUUM), so the screen can name
it. A nonzero return cancels: a normal sync is rolled back by rslib (the bridge drops it after 3 s
if rslib has not stopped), a full download keeps the old collection, and a cancel at a step's
start stops before the step. A step itself gives no callback while it runs; a cancel asked for
during it takes effect after it.

**Errors.** `RSL_E_AUTH` (wrong password, or the host key refused), `NETWORK` (offline, DNS,
refused, timeout, a connection lost in the middle of a transfer), `TLS` (a refused certificate or
handshake), `SERVER`, `CONFLICT`, `CLIENT_TOO_OLD`, `CLOCK` (rslib refuses a clock more than 300 s
off the server's; since 0.2.3 also a certificate refused for its dates, expired or not yet valid,
against the device's clock), `SANITY` (the next sync must be a full one), `TOO_LARGE` (the
collection over the server's upload limit; since 0.2.3 also over one of the bridge's memory limits,
which the message names: a reply over 16 MiB, a zstd window over 8 MiB, a media file over 100 MiB),
`CANCELLED`, `DB`, `IO` (a full card too), `NOT_FOUND`, `ARG`, `STATE`.

## Patches, and carrying them on an Anki update

`patches/anki-26.09.3.patch`: 644 added and 49 removed lines in 15 files of Anki's tree (0.2.3).

| File | Why |
| --- | --- |
| `Cargo.toml` (workspace) | the bridge as a member; tokio without `signal` (the Vita has no signals); the `vita-z`/`vita-s` size profiles; ring from `afv_vendor/` (excluded from the members), so crate hashes do not depend on the build directory |
| `rslib/Cargo.toml` | tokio's `signal` back for every target but the Vita |
| `rslib/src/sync/http_server/mod.rs` | the sync server's Ctrl-C wait left out on the Vita |
| `rslib/src/lib.rs` | `pub mod progress`: the bridge polls progress and cancels |
| `rslib/src/media/files.rs` | `normalize_filename` public: `rsl_media_status` looks a name up as `add_file` does. Every media file written through a temporary file beside the media folder (never in it, where the folder scan would take a partial file for a new one and upload it), synced and renamed (audit-afv-deep B1); `add_file_from_ankiweb_streamed`, a downloaded file written as it is read, its SHA-1 computed on the way |
| `rslib/src/sync/media/{download,syncer}.rs`, `http_client/mod.rs` | a media download streamed into a temporary file (`download_files_to_file`, at most 100 MiB + 8 MiB: the server's 2.5 MB batch and one file more) and its files streamed out of it; the zip's end record checked first (at most the files asked for and `_meta`, a directory of at most 1 MiB, no zip64), `_meta` at most 1 MiB, a file over rslib's 100 MiB skipped (audit-afv-deep B2) |
| `rslib/src/sync/login.rs`, `http_client/io_monitor.rs` | the login request's copy of the password and every request body zeroed after use |
| `rslib/src/error/network.rs` | a network error keeps its causes (rustls's), so a refused certificate is told apart from an unreachable server |
| `rslib/src/sync/http_client/{io_monitor,mod,full_sync}.rs`, `rslib/src/sync/collection/download.rs`, `upload.rs` | full uploads and downloads streamed between the socket and files (as released, rslib holds the whole collection in memory), the download through its temporary file's own handle (opening the path again could recreate the file after a cancel removed it), no longer than the `anki-original-size` the server declared (Anki's server sets it to the body's size) and at most 300 MiB (rslib's own upload limit, 3 × 100 MiB uncompressed); the step progress before the integrity check and VACUUM. Every other reply held in memory is at most 16 MiB: its buffer starts at 64 KiB and grows as the reply arrives, never past the declared size nor the limit, and a declared size over it is refused before reading (audit-afv-bridge F1: as released, the client allocated what the server declared). Any 3xx other than rslib's 308 is an error (the bridge's client follows no redirect) |
| `rslib/src/sync/request/header_and_stream.rs` | the client's zstd decoder accepts a window of at most 8 MiB (2^23: every level up to 19; Anki's server compresses at the default level, a 2 MiB window), not zstd's own limit of 128 MiB, which a hostile server could use to break the memory budget |

`patches/ring-0.17.14.patch` (6 lines): the Vita added to the targets that get ring's ARM assembly
(`linux32` format; it is ARM EABI and ELF). Not patches, but part of the build: SQLite built with
`SQLITE_OS_OTHER` and the bridge's VFS on the Vita, C dependencies built without `-fPIC`
(`vita-elf-create` takes no GOT-relative relocations), and rslib's strings from Anki's English core
templates only (`EXTRA_FTL_ROOT` empty, as AnkiDroid's build supplies its own): the Qt desktop's
are not needed, and with them the build was not reproducible (Anki's i18n build joins a module's
core and Qt text in `HashMap` order).

**On an Anki update** (a new tag, which the tests' server, `ci/requirements-anki.txt`, moves to at
the same time):

1. Set the tag and commit in `build.sh` and `ci/prefetch.sh`; check out the new tag and apply the
   patch (`git apply --3way`); resolve what does not apply. The streaming and limit parts touch
   `io_monitor.rs`, `http_client/mod.rs`, `full_sync.rs`, `collection/{upload,download}.rs`,
   `media/files.rs` and `sync/media/{download,syncer}.rs`; the rest are a few lines each.
2. Take the new tag's `Cargo.lock`, then `build.sh lock` adds the bridge's entries back without
   changing any other crate; review the diff. If ring's version moved, re-check its one
   `ASM_TARGETS` entry and its SHA-256 in `build.sh` and `ci/prefetch.sh`.
3. Regenerate the patch from the tree (`git diff` in `WORK/anki`, without `Cargo.lock`), then run
   `build.sh licences`.
4. Run both CI jobs (`tools/local_ci.sh rslib-host rslib-vita`): the suite against the new server,
   the Vita build twice with its checks.

Upstreaming the streaming and error-cause patches, and `vita` in ring's table, would leave the
workspace entries, the tokio `signal` lines and the two `pub` changes.

## Memory

Peak heap of a sync call on the host, every malloc'd byte counted (Rust, SQLite, zstd, rustls and
ring: `heapcount.so`), with the Vita's SQLite settings (`sqlite_cache_kib` 2048,
`sqlite_soft_heap_kib` 4096). "Work" is the peak minus the 1.6 MiB an open collection holds.
Measured on the host, 2026-10-19 (`tests/ram.sh`, the Vita-VFS host build of the bridge at
6dd73dd, in CI's container), with collections made by the pinned anki package (Basic notes shaped
like mined ones, a third of the cards with four reviews; the 10k one with 20 MB of media in 340
files). MiB:

| Call | 1,000 notes | 10,000 notes | 50,000 notes (a 34 MB file) |
| --- | ---: | ---: | ---: |
| full download | 5.13 (work 3.57) | 6.88 (5.32) | 6.88 (5.32) |
| normal sync (20 notes, 20 reviews from the desktop) | 5.67 (4.07) | 6.72 (5.12) | 7.43 (5.82) |
| full upload | 5.29 (3.68) | 5.49 (3.89) | 5.49 (3.89) |
| `rsl_notes_foreach`, every note | 2.07 (0.47) | 3.63 (2.03) | 3.63 (2.03) |
| media sync, 340 files / 20 MB down | | 5.95 (4.35) | |

The process's whole peak RSS, code included, was 11.6-23.8 MiB. What grows from 1,000 to 10,000
notes is SQLite's page cache filling to its 2 MiB cap; from 10,000 to 50,000 the peaks are flat
(the normal sync's +0.7 MiB is the same cache). As released, without the streaming patch and these
two settings, a 50,000-note full upload peaked at 72.3 MiB and a full download at 38.5 MiB
[measured on the host; issue #1, the decision comment].

The buffers, by name:
- the SQLite page cache: `sqlite_cache_kib` (2 MiB), per open collection; VACUUM's temporary copy
  gets the same size (its pages are written to a file in the collection's directory,
  `SQLITE_TEMP_STORE=1`);
- a full transfer: tokio's 8 KiB copy buffer, a 64 KiB file reader, zstd's window (2 MiB at the
  default level; the decoder refuses a frame that asks for more than 8 MiB);
- a reply held in memory (a normal sync's chunks of 250 objects, the deck, config and note type
  lists, media changes, the login): at most 16 MiB (`REPLY_MAX`, `RSL_E_TOO_LARGE` above it), plus
  the 64 KiB it is read through;
- media: rslib's batches of at most 25 files or 2.5 MB, each zip written to a temporary file on the
  card (at most 108 MiB) and each file streamed out of it through a 64 KiB buffer, so memory does
  not grow with a file: a 30 MiB file's download peaked at 5.4 MiB of heap in all (3.8 MiB over
  the open collection's; the bridge's own heap 0.2 MiB) [measured on the host with heapcount, the
  Vita-VFS build, suite section 12, 0.2.3], where audit-afv-deep measured a 61.9 MiB peak on 0.2.2;
- `rsl_add_media` and `rsl_media_status` hold the caller's bytes; `rsl_media_sha1` reads 64 KiB at a
  time; `rsl_notes_foreach` holds one note's fields.

**On the Vita** [estimate]: everything comes from newlib's malloc, so the engine needs a newlib heap
of at least the measured peak (7.4 MiB at 50,000 notes) plus the allocator's overhead and
fragmentation; 16 MiB is a reasonable start, out of the game budget's 256 MiB. Pointer sizes and the
allocator differ from the host's; to measure on a console. The test SELF's code segment is 4.07 MB
(text, below), which the process loads and keeps.

## The Vita build

`armv7-sony-vita-newlibeabihf` (a Tier-3 target: Rust nightly-2026-10-11 with `-Z build-std`), profile
`vita-z` (`opt-level = "z"`, fat LTO, one codegen unit, `panic = "abort"`), every build path remapped
(`--remap-path-prefix`, `-ffile-prefix-map`). Linked with the C test driver into a normal
application's SELF, in CI's image (VitaSDK 2026.08 by digest), measured at 6dd73dd:

| | bytes |
| --- | ---: |
| `libafv_rslib.a` | 14,721,612 |
| test driver ELF: text (code, rodata, exidx) / data / bss | 4,069,012 / 11,020 / 296,404 |
| `.text` / `.rodata` | 2,687,040 / 1,308,384 |
| SELF (`vita-make-fself -c`) | 2,880,781 |

The checks (`ci/check_vita.py`, in the CI job): the only network libraries the ELF imports are
SceNet and SceNetCtl (all imports: SceIofilemgr, SceLibKernel, SceLibRng, SceNet, SceNetCtl,
SceProcessmgr, SceRtcUser, SceSysmem, SceSysmodule, SceThreadmgr, SceThreadmgrCoredumpTime); no
`insecure-http` code or text (that feature is a compile error for the Vita); no build path; and two
clean builds in two directories give byte-identical library, ELF and SELF.

**The C code written here** (the VFS, the test driver, heapcount) is C99, built with `-Wall -Wextra
-Werror`; on the host the VFS and the driver also run the whole suite under ASan and UBSan
(`build.sh host-asan`, in the rslib-host job; SQLite, zstd and ring keep their own builds).

**SQLite on the Vita** (`csrc/sqlite_vfs.c`): `SQLITE_OS_OTHER` with a VFS over newlib's file calls
(sceIo below), randomness from `sceKernelGetRandomNumber`, time from `gettimeofday`, and pthread
mutexes. No file locking: one process and one connection per file (every connection exclusive,
`SQLITE_DEFAULT_LOCKING_MODE=1`), so the app must never open the collection twice, and no other app
may write it. No extension loading.

## TLS

rustls 0.23.45 with ring 0.17.14: TLS 1.2 and 1.3, the whole chain verified and the host name
checked (rustls-webpki). No proxy from the environment; HTTP/1 only, as Anki's own client.

- **Roots**: webpki-roots 1.0.2, Mozilla's set (144 anchors, ISRG Root X1 and X2 among them),
  compiled in and pinned by `Cargo.lock`. A new release updates them by updating the crate (and the
  lock). Without the `roots-builtin` feature, or with `RSL_TLS_NO_BUILTIN_ROOTS`, only the PEM file
  given as `extra_ca_pem` is trusted. `rsl_builtin_roots` gives their number and a SHA-256 over them,
  for the self-test page.
- **A self-hosted server's CA** (`rsl_config.extra_ca_pem`, a PEM file, or since 0.2.2
  `extra_ca_pem_data`/`_len`, its bytes, at most 1 MiB; with `rsl_config.extra_ca_host`). One
  certificate: since 0.2.3 a file with more is refused (`RSL_E_ARG`), as the user is shown and
  confirms one (audit-afv-deep F5).
  AGENTS.md's rules for it are enforced in two places:
  - **The bridge, on every TLS connection**, in its own rustls verifier (`HostScopedVerifier`:
    rustls's WebPKI verifier with the extra roots added, or the built-in roots alone), whatever its
    caller does:
    - the extra roots vouch only for the host name (or IP address) `extra_ca_host` names, compared
      without letter case or a trailing dot; any other host gets the built-in roots only (none with
      `RSL_TLS_NO_BUILTIN_ROOTS`);
    - never for `ankiweb.net` or any host under it: `rsl_new` refuses such an `extra_ca_host`
      (`RSL_E_ARG`), and without `extra_ca_host` (a caller of the 0.2.0 struct, or a test) the
      extra roots serve every host but AnkiWeb's;
    - a server's redirect does not carry them over within a call: rslib follows a 308 at
      `/sync/meta` itself, with the same client, and the connection to the new host is verified
      like any other. Tested: a 308 from `localhost` to `127.0.0.1`, with the test CA for
      `localhost` only, is refused at the new host (`RSL_E_TLS`); with the CA for every host the
      device follows it and reports `new_endpoint` (suite section 10a). Unit tests cover the host
      matching (`cargo test --lib`).
  - **The C layer, across syncs and files**: it stores `new_endpoint` and does not move the pin to
    the new host (the user confirms a CA for the new host again); it gives the host name the user
    confirmed as `extra_ca_host`; and it reads the file once, checks those bytes' SHA-256 against
    `account.json`'s pin, and passes the same bytes as `extra_ca_pem_data` (a path would be read
    again by `rsl_new`, after the check: another app could swap the file in between).
- **http://**: refused (`RSL_E_ARG`) unless the bridge is built with `insecure-http`, which only the
  host tests may use; it does not compile for the Vita. The TLS client itself is https-only, so a
  server's 308 to an `http://` address is not followed either (tested: the sync fails, and no new
  endpoint is reported).
- **A server's redirect**: rslib follows a 308 at `/sync/meta` and the bridge reports the new
  address in `rsl_sync_out.new_endpoint` for the caller to store, whole or not at all (one that does
  not fit the 256-byte field is not reported: the old address keeps redirecting); `rsl_full_sync`
  transfers to the address its own check was redirected to. reqwest follows no redirect
  (`redirect::Policy::none`): a 301, 302, 303 or 307 would have taken the sync header, which holds
  the host key, to the host it names (audit-afv-bridge F3); it is an error now (tested: a 302 is not
  followed).
- **The client string**: rslib sends `anki,26.09.3 (anki-for-vita-<version>),<os>` (in the sync
  header `26.09.3,anki-for-vita-<version>,<os>`; `build.sh` writes the buildhash, `AFV_APP_VERSION`,
  default 0.1.0): servers see the app as anki-for-vita-&lt;version&gt;; AnkiWeb may refuse it until
  Ankitects approve it.
- **Secrets**: the password reaches rslib's login request only. Since 0.2.3 the patch zeroes the
  request's copy (a `String`) once it is serialized, and the JSON body once it is sent; the copies
  inside zstd's encoder, hyper and rustls (the compressed and encrypted body's buffers) are freed,
  not zeroed. The bridge zeroes its own copies of the host key after each call, keeps no copy of the
  password, and scrubs the password, the user name and the host key from every message it returns.
  An endpoint with a user name or password in it is refused (reqwest would send it as Basic auth).
- **The clock**: certificates are checked against the console's time. A certificate refused for its
  dates (expired, or not valid yet) is `RSL_E_CLOCK` since 0.2.3, so the app shows its clock screen
  (audit-afv-deep F3; tested with an expired certificate and one valid from 2099), and rslib refuses
  a sync whose clock is more than 300 s off the server's (`RSL_E_CLOCK`).
- **The probe** (`rsl_tls_probe`, the self-test page): a TCP connection and a TLS handshake with the
  context's roots and the host name checked, then close_notify; no HTTP request, no account. Tested
  against the suite's TLS front only (good, expired, other host, built-in roots only, a closed
  port); the tests never probe a remote host.

## Threads

The bridge runs a tokio current-thread runtime on the caller's thread: the app's sync worker, on
CPU0-2 in a normal application. Besides it there is at most one blocking-pool thread
(`max_blocking_threads(1)`, 256 KiB stack, gone 10 s after its last job), for `getaddrinfo` and a
full sync's file I/O. rslib's own threads (backups, media in the background) are Backend paths the
bridge does not use. A 50,000-note full download, normal sync and note add ran with the main
thread's stack limited to 128 KiB [measured on the host, in the prototype's runs]; 256 KiB for the
sync thread is a start [estimate; ARM's frames and the libraries differ: to measure on a console]. No signals, mmap or dlopen are needed at run time.
One context per process: the Vita VFS keeps its temporary directory and counter in process globals,
which `rsl_open` sets (the app opens one context).

## What the bridge leaves to the C layer above it

The bridge is Anki's engine and nothing more. The C layer (`src/core/`, docs/interface.md):

- **the file interface**: names checked before they touch a path; JSON limits; the inbox, outbox,
  index, `status.json`, `interface.json` and the `.old` rule; a GUID derived when a note has none;
  `duplicate_check` (the bridge has only rslib's first-field check): normalising fields as the
  index does, over `rsl_notes_foreach`, one pass per note type; the duplicate index, built the same
  way;
- **media**: `rsl_media_status` before `rsl_add_media`, and a note rejected when the collection has
  other bytes under its name (`rsl_add_media` would rename the new file, which the note's fields
  would not follow), except its own half copy from a stopped add (the add journal; for copies from
  before 0.2.3, `rsl_media_registered`); the size of an inbox media file (the bridge holds the
  caller's bytes);
- **the account**: storing the host key and the endpoint (`private/account.json`, atomically), a
  `new_endpoint` stored and used from then on, signing out on `RSL_E_AUTH`;
- **the extra CA's rules across syncs** (AGENTS.md; "TLS" above): the bridge trusts the extra roots
  only for `extra_ca_host`, never for AnkiWeb and never for a redirect's other host; the C layer
  gives the host name the user confirmed, passes the bytes whose SHA-256 it checked against
  `account.json`'s pin (`extra_ca_pem_data`), and does not carry the pin over to a `new_endpoint`
  on another host;
- **the sync flow**, as AnkiDroid's: asking the user the full-sync direction when the result is
  `FULL_REQUIRED` (the bridge refuses a direction rslib would not offer), media after the
  collection, the inbox's notes again after a full download (the bridge never re-adds them);
- **the app's duties**: the worker thread, the screen, the PS button and power menu held during a
  sync, starting SceNet (`sceSysmoduleLoadModule(SCE_SYSMODULE_NET)`, `sceNetInit`,
  `sceNetCtlInit`) before the first network call, and its own log (the bridge logs nothing);
- **AnkiWeb**: the bridge syncs with whatever endpoint it is given, AnkiWeb included, as Anki does.
  Only the tests refuse a server that is not local.

## The Vita's rename, and a power cut

vitasdk's newlib renames onto an existing name as `sceIoRemove(new)` then `sceIoRename(old, new)`
[audit-afv-bridge F5, newlib-syscalls.c]. Where a file replaces another, a power cut between the
two leaves neither under the name:
- **a full download's collection**: no `collection.anki2`, and the new collection, synced and
  integrity-checked, as rslib's temporary file (`.tmpXXXXXX`) beside it. Since 0.2.3 `rsl_open`
  takes that file as the collection when it is the only SQLite file of that kind there, and since
  0.2.4 only when it is a whole Anki collection: SQLite's `quick_check` passes (every page, b-tree
  and record checked; indexes are not compared with their tables) and it has the `col`, `notes`
  and `cards` tables. A file that fails (a download stopped in the middle, with the collection
  removed by something else) is removed, with its SQLite side files. Otherwise `rsl_open` makes an
  empty collection and the next sync offers the full download again (the server keeps the
  collection, and an empty one is never uploaded over it). Tested on the host by removing the
  collection and leaving: the whole file (taken), half of it (refused), an SQLite file without
  Anki's tables (refused). The check reads the whole file through SQLite's 2 MiB default page
  cache: its time on a memory card is to be measured on a console;
- **a media file the server changed**: the file is missing until the next media sync. Its scan
  marks the file deleted, but the server's change is fetched again from the same point, and rslib
  takes a server's file over a pending local deletion (`sync/media/changes.rs`): it is downloaded
  again, and no deletion is sent [code read];
- `rsl_open` removes rslib's other temporary files (a stopped media write or zip), and since 0.2.4
  their SQLite side files (`-wal`, `-shm`, `-journal`), once a collection is there.

## To test on a console

SceNet and DNS through newlib; the TLS handshake's time on the Cortex-A9 (ring detects no NEON on
the Vita and runs its plain ARM code; audit-afv-bridge N13); the VFS on the memory card (fsync's
cost, a directory's sync through `sceIoDopen`, rename); a power cut during a full download's
rename, and during a media file's (the recovery above, and the time of its `quick_check` on a
36 MB collection); the peak heap and the stacks; the time of a
36 MB full download and its integrity check.
