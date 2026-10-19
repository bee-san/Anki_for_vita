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
does nothing. Strings are UTF-8; a note's fields and a note type's field names are joined by 0x1F,
as Anki stores them. Results are `RSL_OK` (0) or a negative `RSL_E_*` code, with a message from
`rsl_last_error` that never holds the password, the host key or a file name. No panic crosses the
ABI: the Vita profiles build with `panic = "abort"`, and on the host every entry point is an
`extern "C"` function, at whose boundary Rust aborts an unwinding panic (since Rust 1.81).

| Call | What |
| --- | --- |
| `rsl_new(config)`, `rsl_free` | the runtime and the TLS client: extra roots (a PEM file, or since 0.2.2 its bytes) and the one host name they are for, built-in roots on or off, I/O timeout, SQLite page cache and soft heap limit |
| `rsl_open(col, media_dir, media_db)`, `rsl_close` | a collection (made when missing) and its media |
| `rsl_login(endpoint, user, password)` → hkey | `/sync/hostKey`; the password is not kept |
| `rsl_sync(auth, flags)` → `NO_CHANGES`, `NORMAL_DONE`, `FULL_REQUIRED` with `upload_ok`/`download_ok`; `new_endpoint`, `server_message` | a normal sync, then media with `RSL_SYNC_MEDIA` |
| `rsl_full_sync(auth, upload, flags)` | asks the server first (rslib's own check) and refuses a direction rslib would not offer: an empty collection is never uploaded over the server's |
| `rsl_media_sync(auth)` | media only |
| `rsl_add_note(note, flags)` → note id, duplicate | note type by `notetype_id`, else by name; deck by name (made when missing); fields in the note type's order; tags; GUID (a note whose GUID is there is not added again: `RSL_DUP_GUID`); `created` (seconds) gives the note id `created × 1000` (the next free one) and its modification time; optionally rslib's first-field duplicate check. One transaction: a stop at any point leaves the note with its final id, or nothing of the call |
| `rsl_add_media(name, bytes)` → final name | through rslib's media manager, which stores a name in Anki's normal form and renames a different file under a name in use |
| `rsl_notetype_find(id, name)` → id, field names, count | by id when the collection has it, else by name (case-insensitive, as Anki) |
| `rsl_notetype_get(id)` → kind (standard, cloze), fields, card types, sort field, mtime, usn | |
| `rsl_notetypes_foreach(fn)` | every note type, in id order |
| `rsl_notetype_add_schema11(json)` → id | a NEW note type from Anki's schema-11 JSON (at most 256 KiB), its id kept when free; never changes an existing one; refused (`RSL_E_ARG`) when rslib refuses it. It goes to the server by the next normal sync, with no full sync |
| `rsl_notes_foreach(notetype_id, fn)` | every note (of one note type, or all), in id order: id, GUID, fields. One row in memory at a time; a nonzero return stops it (`RSL_E_CANCELLED`) |
| `rsl_media_status(name, bytes)` → `ABSENT`, `SAME`, `DIFFERENT`; `rsl_media_sha1(name)` | the file the media folder has under a name, looked up as `rsl_add_media` would |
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
handshake; an expired or not-yet-valid certificate usually means a wrong clock), `SERVER`,
`CONFLICT`, `CLIENT_TOO_OLD`, `CLOCK` (rslib refuses a clock more than 300 s off the server's),
`SANITY` (the next sync must be a full one), `TOO_LARGE`, `CANCELLED`, `DB`, `IO`, `NOT_FOUND`,
`ARG`, `STATE`.

## Patches, and carrying them on an Anki update

`patches/anki-26.09.3.patch`: 217 added and 18 removed lines in 12 files of Anki's tree.

| File | Why |
| --- | --- |
| `Cargo.toml` (workspace) | the bridge as a member; tokio without `signal` (the Vita has no signals); the `vita-z`/`vita-s` size profiles; ring from `afv_vendor/` (excluded from the members), so crate hashes do not depend on the build directory |
| `rslib/Cargo.toml` | tokio's `signal` back for every target but the Vita |
| `rslib/src/sync/http_server/mod.rs` | the sync server's Ctrl-C wait left out on the Vita |
| `rslib/src/lib.rs` | `pub mod progress`: the bridge polls progress and cancels |
| `rslib/src/media/files.rs` | `normalize_filename` public: `rsl_media_status` looks a name up as `add_file` does |
| `rslib/src/error/network.rs` | a network error keeps its causes (rustls's), so a refused certificate is told apart from an unreachable server |
| `rslib/src/sync/http_client/{io_monitor,mod,full_sync}.rs`, `rslib/src/sync/collection/download.rs`, `upload.rs` | full uploads and downloads streamed between the socket and files (as released, rslib holds the whole collection in memory), the download through its temporary file's own handle (opening the path again could recreate the file after a cancel removed it) and no longer than the `anki-original-size` the server declared (Anki's server sets it to the body's size); the step progress before the integrity check and VACUUM |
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
   patch (`git apply --3way`); resolve what does not apply. The streaming part touches
   `io_monitor.rs`, `upload.rs` and `download.rs`; the rest are one-line changes.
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
7d5715c, in CI's container), with collections made by the pinned anki package (Basic notes shaped
like mined ones, a third of the cards with four reviews; the 10k one with 20 MB of media in 340
files). MiB:

| Call | 1,000 notes | 10,000 notes | 50,000 notes (a 34 MB file) |
| --- | ---: | ---: | ---: |
| full download | 5.13 (work 3.57) | 6.88 (5.32) | 6.88 (5.32) |
| normal sync (20 notes, 20 reviews from the desktop) | 5.71 (4.10) | 6.75 (5.15) | 7.43 (5.82) |
| full upload | 5.29 (3.68) | 5.49 (3.89) | 5.49 (3.89) |
| `rsl_notes_foreach`, every note | 2.07 (0.47) | 3.63 (2.03) | 3.63 (2.03) |
| media sync, 340 files / 20 MB down | | 5.95 (4.35) | |

The process's whole peak RSS, code included, was 11.4-24.0 MiB. What grows from 1,000 to 10,000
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
- a normal sync: rslib's chunks of 250 objects; the deck, config and note type lists are sent
  whole;
- media: rslib's batches of at most 25 files or 2.5 MB; one file is held whole in its zip, up to
  rslib's own limit of 100 MiB a file;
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
application's SELF, in CI's image (VitaSDK 2026.08 by digest), measured at 7d5715c:

| | bytes |
| --- | ---: |
| `libafv_rslib.a` | 14,715,356 |
| test driver ELF: text (code, rodata, exidx) / data / bss | 4,067,504 / 11,020 / 296,396 |
| `.text` / `.rodata` | 2,685,892 / 1,308,064 |
| SELF (`vita-make-fself -c`) | 2,879,904 |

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
  given as `extra_ca_pem` is trusted.
- **A self-hosted server's CA** (`rsl_config.extra_ca_pem`, a PEM file, or since 0.2.2
  `extra_ca_pem_data`/`_len`, its bytes, at most 1 MiB; with `rsl_config.extra_ca_host`).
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
  not fit the 256-byte field is not reported: the old address keeps redirecting).
- **Secrets**: the password reaches rslib's login request only; rslib copies it into that request
  (a `String` and the JSON body) and frees both after the request, without zeroing them [code read:
  `rslib/src/sync/login.rs`]: the bridge cannot wipe those copies. The bridge keeps no copy, and
  scrubs the password, the user name and the host key from every message it returns.
- **The clock**: certificates are checked against the console's time. A wrong clock fails every
  certificate (`RSL_E_TLS`, its message saying the certificate is expired or not yet valid), and rslib refuses
  a sync whose clock is more than 300 s off the server's (`RSL_E_CLOCK`).

## Threads

The bridge runs a tokio current-thread runtime on the caller's thread: the app's sync worker, on
CPU0-2 in a normal application. Besides it there is at most one blocking-pool thread
(`max_blocking_threads(1)`, 256 KiB stack, gone 10 s after its last job), for `getaddrinfo` and a
full sync's file I/O. rslib's own threads (backups, media in the background) are Backend paths the
bridge does not use. A 50,000-note full download, normal sync and note add ran with the main
thread's stack limited to 128 KiB [measured on the host, in the prototype's runs]; 256 KiB for the
sync thread is a start [estimate; ARM's frames and the libraries differ: to measure on a console]. No signals, mmap or dlopen are needed at run time.

## What the bridge leaves to the C layer above it

The bridge is Anki's engine and nothing more. The C layer (`src/core/`, docs/interface.md):

- **the file interface**: names checked before they touch a path; JSON limits; the inbox, outbox,
  index, `status.json`, `interface.json` and the `.old` rule; a GUID derived when a note has none;
  `duplicate_check` (the bridge has only rslib's first-field check): normalising fields as the
  index does, over `rsl_notes_foreach`, one pass per note type; the duplicate index, built the same
  way;
- **media**: `rsl_media_status` before `rsl_add_media`, and a note rejected when the collection has
  other bytes under its name (`rsl_add_media` would rename the new file, which the note's fields
  would not follow); a cap on a media file's size (the bridge and rslib hold one file whole);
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

## To test on a console

SceNet and DNS through newlib; the TLS handshake's time on the Cortex-A9; the VFS on the memory card
(fsync's cost, rename); the peak heap and the stacks; the time of a 36 MB full download and its
integrity check.
