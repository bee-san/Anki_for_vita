# The app's screens

Anki for Vita's user interface: four pages on libvita2d (`src/app/`), the questions a sync asks, the
worker thread that runs the engine, and how all of it is tested on the host. The engine itself
(`src/core/engine.h`, the contract, on feat/engine) is bee-san/Anki_for_vita#1's other branches. Nothing here has run
on a console yet: hardware is paused, and Vita3K is not evidence (AGENTS.md).

## The pages

A 960 x 544 screen in the layout grammar of Rubi_for_vita's app (its `docs/settings-readability.md`,
copied helpers in `src/app/draw.c`): the title row with the version and "Select: page", four tabs of
220 x 48 at y 52 (Account, Sync, Inbox, About), the page's room from y 112 to 408, a three-line status
box (y 416, 92 pixels) and the controls line at y 535. Titles are 28 pixels, text 24 and 22. The app
opens on the Sync page when an account is stored, else on Account.

| Page | What it shows | Enter, or a touch on its card |
| --- | --- | --- |
| **Account** | "Not signed in", "Signed in as *user*" or "The account file cannot be read"; the server (AnkiWeb with its host, or one's own server's host name); the last sync. Below: the AnkiWeb note (signed out, or signed in to AnkiWeb): *Anki for Vita is not an approved AnkiWeb client yet: AnkiWeb may refuse it. A self-hosted Anki sync server works.* Then the extra-roots card (below). | Sign in, or Sign out; △: the extra-roots pin |
| **Sync** | "Sync now"; the inbox's notes waiting (a listing of `inbox/<client>/*.json`), the last sync's time and how the last try ended; while it runs, its stage and progress (bytes for a full download or upload, counts otherwise) and a bar; a short "How it works". | Sync now |
| **Inbox** | One row per client (an app that hands in notes), four rows in view: *n waiting, n added, n not synced yet, n duplicate, n rejected*, and beside the client's name *n for a newer app* (notes of a `v` this app does not know: the page says to update it) and *n unreadable*, counted on the worker from the inbox and the outbox (`src/app/counts.c`, docs/interface.md). Up/Down (they wrap), the left stick (it stops at the ends) and a touch choose a row; Start counts again. | none |
| **About** | The version; what the app does; the file interface; the AnkiWeb note; the licence, **AGPL-3.0-or-later** (the app links Anki's rslib), and its source offer: `Anki_for_vita-<version>-source.tar.gz`, released beside the VPK, and github.com/bee-san/Anki_for_vita. | none |
| **Self-test** (the test build only) | The checks (below) and their results, a row each. | Enter: run; □: Export logs |

`build/app-host/afv-render-pages DIR > frames.jsonl` (`host/tests/render_pages.c`) drives the app into
each page and question with the fake engine and writes each frame's drawing calls;
`tools/render_frames.py frames.jsonl OUT` draws them with a desktop font (Pillow). The pictures show
the layout as the host computes it with the stub's text widths, not the console's PVF rendering.

Select or a tab changes the page (a stick still pushed moves nothing on the new page); Start
reloads the page; Cancel leaves the app, or stops a running sign-in or sync. The hints name the
console's own Enter and Cancel (○ and × swap with `/CONFIG/SYSTEM/button_assign`).

## Signing in and out

Sign in is a question, then the system keyboard, step by step:

1. **Sign in to**: *AnkiWeb* / *My own server* / *Cancel*. One's own server's address is typed
   (`SCE_IME_TYPE_URL`, starting from `https://` or the address typed before). It must be the
   engine's one endpoint grammar (`src/core/account.h` `afv_endpoint_ok`; audit-afv-app F1):
   `https://`, a host of `[A-Za-z0-9.-]` or a bracketed IPv6 literal, an optional port 1-65535, a path
   of `[A-Za-z0-9._~/-]`; never a user name or password (`@`), `\`, `%`, `?`, `#` or a space, and the
   page says which. The scheme is taken in any letter case, the host is stored in lower case
   (`afv_endpoint_lower`), and a `/` is added at its end, as Anki's own settings take it. `http://` is
   refused in every build (*Only https:// addresses: the password and the server's key must be
   encrypted on the way.*).
2. The user name (`SCE_IME_TYPE_MAIL`: AnkiWeb's is an e-mail address), the one typed before offered.
3. The password, masked (`SCE_IME_DIALOG_TEXTBOX_MODE_PASSWORD`), never offered back.

The address, the user name and the password keyboards have no automatic capital and no predictive
text (`SCE_IME_OPTION_NO_ASSISTANCE`), which would learn them. A cancel at any step, or an empty
answer, changes nothing. The sign-in then runs on the worker with its stage on the Account page;
its result is the engine's sentence.

**The password** is typed into one buffer, `afv_job_password()` (`src/app/job.h`), and wiped with
a wipe the compiler cannot drop (`src/app/secure_wipe.h`) as soon as `afv_sync_sign_in` returns, and
on every path where a sign-in does not start (a cancel, an empty one, no memory, no thread). The
keyboard's own UTF-16 buffer is wiped before its dialog ends (`src/app/text_entry.c`).

**Sign out** asks first (*Cancel* focused): it removes the key, and the Vita's copy of the collection
stays. A removal that fails is said (*Could not remove every file of the account*), and Sign out
can be chosen again. An unreadable account file offers only Sign out, which removes it.

## Syncing

A sync is `afv_sync_run` on the worker, its stage and progress on the Sync page, Cancel stopping it.
How it ends:

| The engine's result | The page |
| --- | --- |
| no changes / synced | the engine's sentence (else *Already in step: nothing to sync.* / *Synced.*), then *Inbox: n added, n already there, n duplicate, n rejected.* when it added any |
| full sync needed | **Select the collection to keep** (AnkiDroid's wording): *Download from the server* (focused), *Upload from this Vita*, *Cancel*, each direction only when the engine allows it, the text saying what each replaces. *Upload* asks again, **Replace collection**, with *Cancel* focused. *Cancel* changes nothing (*The next sync asks again*). Neither direction possible: the engine's sentence. |
| the key refused (`AFV_E_SYNC_AUTH`) | the key is removed, as AnkiDroid does, and **Sign in again** offers the sign-in |
| the clock (`AFV_E_SYNC_CLOCK`) | the engine's sentence and *Check the date and time in the Settings app (Date & Time): this Vita's clock says 2026-10-19 17:53.* |
| stopped | *Stopped. Nothing was lost: the next sync goes on from here.* |
| any other error | the engine's sentence (the server's own message as given), else a sentence for its code |

A download needs no second confirmation, unlike AnkiDroid's: the Vita's copy has no reviews or
edits of its own, and the inbox's notes stay in the inbox until the server has them, so they are
added to the downloaded collection again.

## The worker, its memory, the PS button

While a sign-in, a sync or a self-test runs, the engine is the worker's: no page calls it (engine.h: one
call at a time; audit-afv-deep F1). The pages keep the account and the extra-roots file as they last
read them, and read them again when the job ends; the triangle and the questions wait for the end.

`src/app/job.c` runs one job at a time: a sign-in, a sync, or the Inbox page's count. For a sign-in
or a sync, for the whole job:

- **The engine's memory**: one block of `afv_sync_arena_bytes()` rounded up to 4 KiB, taken with
  `sceKernelAllocMemBlock(USER_RW)` as the job starts and freed once its thread is joined. A refused
  block starts nothing: *Not enough memory to sync: it needs n MB. Nothing was changed.*
- **The PS button and the power-off menu** are locked (`sceShellUtilLock`, as Rubi_for_vita's
  installs and VitaShell's do) and auto-suspend is held (`sceKernelPowerTick` at the start and every
  10 s), released when the job is joined or at once when it cannot start.
- **Leaving the app** (`afv_app_quit`) during a job stops it, joins it, and releases everything; a
  count is stopped the same way, and a count running when a sync or a sign-in starts is stopped first.

| Memory | Size | Where from |
| --- | --- | --- |
| The engine's block | `afv_sync_arena_bytes()`, rounded up to 4 KiB (12 MiB with the rslib engine) | the engine (the fake's: 1 MiB + 5 B, so 1,052,672 B) |
| The worker's stack | 2 MiB with the engine (`AFV_JOB_STACK`, `0x200000` in the ELF), 256 KiB without | [estimate] rslib's stack use on the console is not measured |
| newlib's heap | 48 MiB with the engine (`AFV_HEAP_BYTES`, `0x03000000` in the ELF), 16 MiB without | [estimate] for the bridge's own heap (engine.h `AFV_BRIDGE_HEAP_ESTIMATE`, 8 MiB [host-measured]), libvita2d, the font and keyboard libraries, and the extra-roots reader's 160 KiB, taken with `malloc` for each read of the file and freed (`read_roots`, `roots_trust`) |
| The app's static buffers | the Inbox count's 148,576 B (`c.0`: a note read whole and its strings, to read its `v` as the engine does), the text layouts 5,324 B, a job's result 3,752 B, the counts 1,044 B, the question 852 B, ... | [measured: `arm-vita-eabi-nm` of the no-engine ELF at 2c4321f] |
| newlib's thread structures | 276,480 B of `.bss` (`reent_list`) | [measured: the same] |

The Vita build of `2c4321f` with no engine: `eboot.bin` 104,110 B, the VPK 117,164 B (with LICENSE.txt);
the ELF's text 120,148 B, data 4,548 B, bss 446,976 B [measured: vitasdk/vitasdk:2026.08 by digest].
With the engine, the release builder's figures (below) are the current ones.

## The log

`private/log.txt` (`src/app/applog.c`): a line per event, with the Vita's local time, rotated at
1 MiB to `log.old.txt`. The lines say what happened with numbers (as the host tests write them):

```text
2026-10-19 08:53:20 sign in: server sync.ankiweb.net rc=0, arena peak 4096 of 1052672 B
2026-10-19 08:53:20 sync: mode=normal rc=0 outcome=1 added=3 present=1 duplicate=1 rejected=0 done=4, 812 KB down, 0 KB up, 5 media up, 0 media down, 1234 notes, index keys 1200, arena peak 0 of 1052672 B
2026-10-19 08:53:20 sign out: rc=0
```

They never hold a user name, a password, a host key, a server's path, port or user part (its host
name at most), card text, vocabulary or a note's or a medium's file name. The host tests read the
log after every path and look for each of them.

## Tests

`cmake -S host/tests -B build/app-host -G Ninja && cmake --build build/app-host && ctest --test-dir
build/app-host`: the real `src/app` with the scripted SDK (`host/tests/stubs/`: the memory card on
files with the Vita's rename and chosen faults, POSIX threads behind the SDK's, memory blocks, the PS
button lock, scripted keyboard replies, libvita2d's drawing recorded) and the fake engine
(`host/tests/fake_engine.c`: engine.h's functions, scripted, gated so that a test draws frames while
a call waits, recording the server, user, password and arena it was given). Every suite runs under
ASan and UBSan. CI's job is `ci/jobs/app-host.sh`; `ci/jobs/app-vita.sh` builds the VPK.

| Suite | What it covers |
| --- | --- |
| `applog` | a line with the local time, a line cut at its cap, the rotation at 1 MiB (one older file kept), nothing while off |
| `counts` | every result status, what a reader skips, results under their `.old` name, unreadable results, more clients than listed, a stop, an unreadable folder |
| `app` | the pages' layout and tabs; sign-in to AnkiWeb and to one's own server, an `http://` address, bad addresses, the keyboard cancelled at each step, an answer too long for its room, a wrong password, a stop; sign out confirmed, cancelled and failed; an unreadable account; syncs with no changes and synced, stopped half way, every error, the clock, a refused key; the full-sync question both ways, one way and none, Upload's confirmation; no memory, no thread; the keep-awake tick; leaving during a sync, a sign-in and a count; the Inbox page's rows, touch and stick; the log; the PS button lock, the block and the thread released after every job; the extra-roots pin (the question, a file of several certificates refused, the triangle in every state, AnkiWeb); no engine call while a sync runs (F1); each password wipe on its own (F6 M14a, M14b) |
| `app_testbuild` | the test build (`AFV_TEST_BUILD`): its version and five tabs, the Self-test page and its rows, a failing and a stopped run, Export logs (nothing secret in any file), the verbose log |
| `main` | the Vita entry's loop until Cancel, its exit, the platform it gives the engine, no font |
| `engine_none` | the Vita build's engine stand-in |

Not verified (no console): the PVF font's widths (the tests use stub metrics), the keyboard's types
and options on firmware, `sceShellUtilLock` from a normal unsafe application, the frame rate, and
every console figure above marked as an estimate.

## The extra-roots file

A file of more than one certificate is never trusted (audit-afv-deep F5: the bridge would trust each of
them, and a question can show one): the sign-in's question says how many it holds and that only a file
of one, the server's own CA, is trusted ("Sign in without it", Cancel); the card says so in red; the
triangle only turns off a pin made before.

`private/extra_roots.pem` is a self-hosted server's own CA (AGENTS.md, Security; docs/engine.md). Any
app can write it, so it is trusted only when the user turns it on for one server, never for AnkiWeb
(`afv_host_is_ankiweb`: `ankiweb.net` and every name under it), and the engine pins the file's SHA-256
with that host in `account.json`.

- **At a sign-in to one's own server** with the file there: after the address and before the user
  name and password, the question *Trust this certificate authority?* shows the host, the first
  certificate's subject (one line) and its whole SHA-256 fingerprint (two lines of 16 pairs), and
  *Any app can write that file: trust it only if it is your server's CA.* "Don't trust it" is focused;
  "Trust it" passes the SHA-256 shown to `afv_sync_sign_in_trusting`; Cancel ends the sign-in. An
  AnkiWeb sign-in, or an address under `ankiweb.net`, asks nothing.
- **The Account page's card**, from `afv_sync_extra_roots_info` and the account's `extra_roots` and
  `extra_roots_changed`: *CA in use for host* with the subject and fingerprint; *Not trusted for host
  (△)*; in red, the file *changed since you trusted it* (its new subject and fingerprint) or *is gone*:
  syncs are refused, and the Sync page says so before starting one; *never used for AnkiWeb*; *a
  sign-in to your server asks about it* (signed out); *cannot be read*.
- **△** (signed in to one's own server): *Stop trusting it* (`afv_sync_trust(NULL)`), *Trust it* for a
  file not trusted yet or changed (`afv_sync_trust` with the SHA-256 the question showed: a file that
  changed again meanwhile is refused and nothing changes), Cancel focused.

The file is read on the main thread for the Account page and the questions, with an arena of 160 KiB
taken for the call (`ROOTS_ARENA`: the file, at most 64 KiB, and its first certificate's DER, with
room; `src/core/roots.c`). The log says only that the pin went on or off, never the subject, the
fingerprint or the host.

## The test build

`vita/CMakeLists.txt` `AFV_FLAVOUR=test` (tag `AFV_TEST_TAG`, `test.1`) is the owner's debug build
(`src/app/flavour.h`): the whole build, the engine's C layer included, gets `AFV_APP_VERSION`
`0.1.0-test.1` (engine.h's `0.1.0` with the tag), so the header, About and `interface.json`'s
`app_version` say it (param.sfo keeps APP_VER 00.10; the bridge's client string is rslib's own until
`rsl_config` has a field for the app's version); it logs verbosely to `ux0:data/Anki_for_vita/log.txt` (the pages, the questions by
number, the keyboards' fixed titles, each job's stages; never typed text, a user name, a key, card text
or vocabulary); and it has a fifth page, **Self-test** (`src/app/selftest.c`). Enter runs the checks
on the worker, with the job's block and the PS button held as for a sync:

- **Storage**: `ux0:data/Anki_for_vita/` and `private/` written, read back and cleaned; `inbox/` and
  `outbox/` folders (or absent);
- the engine's five, through `afv_sync_self_test` (anki-sync-c's): **TLS** (the bridge's
  `rsl_tls_probe`: a handshake to `sync.ankiweb.net` with the certificate check, no request), **Roots**
  (`rsl_builtin_roots`: the bundled roots' count and pin), **Collection** (a scratch one opened),
  **Inbox dry run**, **Index dry run**; the build with no engine says it has none;
- **Memory**: `sceKernelGetFreeMemorySize`, with the block taken.

Each row says PASS or FAIL and one sentence; each is logged. **Export logs** (□) copies the log,
`status.json`, the outbox's counts and the last self-test into `ux0:data/Anki_for_vita/export/`.

## The release

`tools/make_release.sh LIB TEST_LIB OUT` (CI's `app-vita-rslib` job runs it, after building the bridge
twice: `engine/rslib/build.sh` with `AFV_APP_VERSION` 0.1.0 and 0.1.0-test.1, the client string a sync
server sees) builds both flavours with the rslib engine, each with its bridge, each twice in two
directories, and fails unless `eboot.bin` and the VPK are byte for byte the
same (the VPK's times, modes and compression are fixed by `tools/repro_vpk.py`: audit-afv-deep N7). It
writes `Anki_for_vita-<version>.vpk`, `Anki_for_vita-<version>-test.1.vpk`, the source archive each
About page offers (the tree in a fixed order, owner and time: `SOURCE_DATE_EPOCH`) and `SHA256SUMS`.

## The engine

The pages call `src/core/engine.h` (feat/engine's, self-contained: `arena.h` and `fs.h`):
`afv_engine_start` with the platform (`src/app/main.c`: the Vita's root, `src/vita/vita_fs.c`'s files, the
app's log, the clock in seconds UTC; `net_start`, which starts SceNet before the first network call: `src/vita/vita_net.c`'s
`afv_vita_net_start` in the build with the engine), then `afv_sync_account_load`
(with the pin's `extra_roots` and `extra_roots_changed`), `afv_sync_sign_out`,
`afv_sync_sign_in_trusting`, `afv_sync_extra_roots_info`, `afv_sync_trust`, `afv_sync_run`,
`afv_sync_arena_bytes`. A sync brings the collection up to date, then adds the inbox's notes, then
sends them (docs/interface.md); the progress line follows the stages, the duplicate index's included.
The stages are `AFV_SYNC_STAGE_*`, with bytes for a full download or upload; a result's `message` is
one or two sentences, the server's own as given.

The Vita build's engine is a choice (`vita/CMakeLists.txt` `AFV_ENGINE`):

- `none` (the default, and CI's `app-vita` job, which has no Rust toolchain): `src/app/engine_none.c`.
  No network code at all; the account is the engine's file, read and removed through the engine's one
  module for it, `src/core/account.c` (an engine build's account reads, and Sign out removes it; its
  tests are the engine's, in `tests/unit/test_core.c`); a sign-in or a sync says that this build
  cannot. The host tests' fake engine (`host/tests/fake_engine.c`) keeps its account there too, through
  `src/vita/vita_fs.c` on the scripted memory card.
- `rslib` with `AFV_RSLIB_VITA_LIB` (the bridge's `libafv_rslib.a` for `armv7-sony-vita-newlibeabihf`,
  `engine/rslib/build.sh setup vita`): feat/engine's C layer (`src/core`, `src/index`, `src/vita`: its
  `vita/build.sh` list), `src/vita/vita_net.c` starting SceNet (its module, `sceNetInit` with a 256 KiB
  static pool, `sceNetCtlInit`, once), with newlib's heap at 48 MiB and the worker's stack at 2 MiB
  [estimates]. Every build also has the C layer's bridge-free `jstream`, `names`, `roots` and
  `afv_sha256`: the Inbox page reads a note's `v` with the engine's own rule (inbox.c's `top_v`: valid
  UTF-8, 2 or more is a later version), and AnkiWeb's hosts are the engine's. The
  app is AGPL-3.0-or-later then. `tools/check_app_imports.py` checks the eboot: no network library
  without the engine; SceNet and SceNetCtl, never SceHttp or SceSsl, with it.

**The rslib link, measured** (the vitasdk 2026.08 container, 2026-10-19, at `8662e32`): with the
bridge CI's rslib-vita job built reproducibly from exp/engine-rslib `7d5715c` (afv_rslib 0.2.1, ABI 2,
vita-z, `libafv_rslib.a` 14,715,356 B, sha256 `ad4c335c…2071`), `eboot.bin` is 2,969,356 B (sha256
`45ee68dd…145c`), the VPK 2,951,346 B; the ELF's text 4,170,736 B, data 13,020 B, bss 735,860 B
(SceNet's 256 KiB pool and the Inbox count's 128 KiB of note buffers included); 23 import libraries,
the network's SceNet and SceNetCtl only. CI's `app-vita-rslib` job (`ci/jobs/app-vita-rslib.sh`, with
no network: `ci/Dockerfile.app-vita-rslib` is engine-vita's image with libvita2d) builds the bridge
from the tree as engine-vita does and links the app with it; `app-vita` stays the build with no engine
(its image carries libvita2d too).

What the engine's link still needs: its worker stack's need (`AFV_JOB_STACK`, 2 MiB [estimate]) and its
heap's (`AFV_HEAP_BYTES`, 48 MiB [estimate] for engine.h's `AFV_BRIDGE_HEAP_ESTIMATE`, 8 MiB
[host-measured], with room), both measured on a console.
