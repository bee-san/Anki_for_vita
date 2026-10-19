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
| **Account** | "Not signed in", "Signed in as *user*" or "The account file cannot be read"; the server (AnkiWeb with its host, or one's own server's host name); the last sync. Below: the AnkiWeb note (signed out, or signed in to AnkiWeb): *Anki for Vita is not an approved AnkiWeb client yet: AnkiWeb may refuse it. A self-hosted Anki sync server works.* While `private/extra_roots.pem` is there: *Extra certificate authorities in use* (AGENTS.md). | Sign in, or Sign out |
| **Sync** | "Sync now"; the inbox's notes waiting (a listing of `inbox/<client>/*.json`), the last sync's time and how the last try ended; while it runs, its stage and progress (bytes for a full download or upload, counts otherwise) and a bar; a short "How it works". | Sync now |
| **Inbox** | One row per client (an app that hands in notes), four rows in view: *n waiting, n added, n not on the server yet, n duplicate, n rejected* (and *n unreadable*), counted on the worker from the inbox and the outbox (`src/app/counts.c`, docs/interface.md). Up/Down (they wrap), the left stick (it stops at the ends) and a touch choose a row; Start counts again. | none |
| **About** | The version; what the app does; the file interface; the AnkiWeb note; the licence, **AGPL-3.0-or-later** (the app links Anki's rslib), and where the source is. | none |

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
   (`SCE_IME_TYPE_URL`, starting from `https://` or the address typed before). It must be
   `https://` with a host name and no space; `http://` is refused (*Only https:// addresses: the
   password and the server's key must be encrypted on the way.*), except in the host test build with
   `AFV_SYNC_ALLOW_HTTP`, which a Vita build refuses to compile (`#error` in `src/app/app.c`). A `/`
   is added at its end, as Anki's own settings take it.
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
| The engine's block | `afv_sync_arena_bytes()`, rounded up to 4 KiB | the engine (the fake's: 1 MiB + 5 B, so 1,052,672 B) |
| The worker's stack | 256 KiB (`AFV_JOB_STACK`) | [estimate] the engine's pull request measures its need and sets it |
| newlib's heap | 16 MiB (`AFV_HEAP_BYTES`, `src/app/main.c`) | [estimate] libvita2d's structures, the font and keyboard libraries; the app's own code does not `malloc` |
| The app's static buffers | 27,200 B of `.bss` (the inbox count's work and file buffers 17,440 B, the text layouts 5,068 B, a job's result 1,856 B, the counts 980 B, the question 848 B, ...) | [measured: `arm-vita-eabi-nm` of the linked ELF] |
| newlib's thread structures | 276,480 B of `.bss` (`reent_list`) | [measured: the same] |

The Vita build of `9dc3d1d` (no engine: `src/app/engine_none.c`): `eboot.bin` 91,411 B, the VPK
92,592 B; the ELF's text 105,364 B, data 4,496 B, bss 312,720 B [measured: `ci/jobs/app-vita.sh` in
vitasdk/vitasdk:2026.08 by digest].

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
| `account` | the account file: a round trip, 40 malformed files and every cut of a valid one, a failure and a power cut at each of a save's calls, sign out with leftovers and failed removals, the host name, the log |
| `applog` | a line with the local time, a line cut at its cap, the rotation at 1 MiB (one older file kept), nothing while off |
| `counts` | every result status, what a reader skips, results under their `.old` name, unreadable results, more clients than listed, a stop, an unreadable folder |
| `app` | the pages' layout and tabs; sign-in to AnkiWeb and to one's own server, an `http://` address, bad addresses, the keyboard cancelled at each step, an answer too long for its room, a wrong password, a stop; sign out confirmed, cancelled and failed; an unreadable account; syncs with no changes and synced, stopped half way, every error, the clock, a refused key; the full-sync question both ways, one way and none, Upload's confirmation; no memory, no thread; the keep-awake tick; leaving during a sync, a sign-in and a count; the Inbox page's rows, touch and stick; the log; the PS button lock, the block and the thread released after every job |
| `app_http` | the same app built with `AFV_SYNC_ALLOW_HTTP`: an `http://` address is used |
| `main` | the Vita entry's loop until Cancel, its exit, the platform it gives the engine, no font |
| `engine_none` | the Vita build's engine stand-in |

Not verified (no console): the PVF font's widths (the tests use stub metrics), the keyboard's types
and options on firmware, `sceShellUtilLock` from a normal unsafe application, the frame rate, and
every console figure above marked as an estimate.

## The engine

The pages call `src/core/engine.h` (feat/engine's, self-contained: `arena.h` and `fs.h`):
`afv_engine_start` with the platform (`src/app/main.c`: the Vita's root, `src/vita/fs.c`'s files, the
app's log, the clock in seconds UTC; `net_start`, which starts SceNet before the first network call,
comes with the engine's Vita port), then `afv_sync_account_load` (with `extra_roots`, which the
Account page shows), `afv_sync_sign_out`, `afv_sync_sign_in`, `afv_sync_run`, `afv_sync_arena_bytes`.
The stages are `AFV_SYNC_STAGE_*`, with bytes for a full download or upload; a result's `message` is
one or two sentences, the server's own as given.

The Vita build's engine is a choice (`vita/CMakeLists.txt` `AFV_ENGINE`):

- `none` (the default, and CI's `app-vita` job, which has no Rust toolchain): `src/app/engine_none.c`.
  No network code at all; the account is `src/app/account.c`'s file (an earlier build's reads, and
  Sign out removes it); a sign-in or a sync says that this build cannot. The host tests' fake engine
  (`host/tests/fake_engine.c`) keeps its account there too.
- `rslib` with `AFV_RSLIB_VITA_LIB` (the bridge's `libafv_rslib.a` for `armv7-sony-vita-newlibeabihf`,
  `engine/rslib/build.sh setup vita`): feat/engine's C layer (`src/core`, `src/index`, `src/vita/fs.c`)
  and `src/vita/net.c` (`net_start`: SceNet's module, `sceNetInit` with a 256 KiB static pool,
  `sceNetCtlInit`, once), with newlib's heap at 48 MiB and the worker's stack at 2 MiB [estimates]. The
  app is AGPL-3.0-or-later then. `tools/check_app_imports.py` checks the eboot: no network library
  without the engine; SceNet and SceNetCtl, never SceHttp or SceSsl, with it.

**The rslib link, measured** (the vitasdk 2026.08 container, 2026-10-19): feat/engine `a5f264d`'s
`store_rslib.c` calls the bridge's ABI 2 (`rsl_notetype_find`, `rsl_notetype_get`,
`rsl_notetype_add_schema11`, `rsl_notes_foreach`, `rsl_media_status`), but the committed
`engine/rslib/bridge/include/afv_rslib.h` and the only Vita build of the bridge (exp/engine-rslib
`2c234e3`, anki-sync-rust's `fresh/target-vita/.../vita-z/libafv_rslib.a`) are ABI 1. With ABI 2's
header, everything compiles and links but those five functions. With them stubbed (an experiment,
not committed): `eboot.bin` 2,915,513 B, the VPK 2,898,324 B, text 4,150,228 B, data 12,996 B, bss
603,892 B (SceNet's pool included), 23 import libraries, the network's SceNet and SceNetCtl only. The
app's link waits for the bridge's ABI 2 for the Vita.

What the engine's link still needs:

- the bridge's ABI 2, committed and built for the Vita;
- its worker stack's need (`AFV_JOB_STACK`, 2 MiB [estimate]) and its heap's (`AFV_HEAP_BYTES`,
  48 MiB [estimate] for engine.h's `AFV_BRIDGE_HEAP_ESTIMATE`, 8 MiB [host-measured], with room);
- `src/vita/fs.h` renamed (its `#include "fs.h"` finds itself, not `src/core/fs.h`; the builds here
  include `src/core/fs.h` ahead of it).
