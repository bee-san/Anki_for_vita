# Third-party code

Every file that came from another project, and every pinned download, with its source and licence.

`engine/rslib/` is the rslib engine prototype (issue #1). It links Anki's rslib, so it is
**AGPL-3.0-or-later**, as rslib is. No app build links it yet. An app build that does makes the app
AGPL-3.0-or-later, and `LICENSE` and the README change in that pull request (AGENTS.md).

## Patches to other projects' code (the patch files carry their context lines)

| Path | Source | Version | Licence | What it changes |
| --- | --- | --- | --- | --- |
| `engine/rslib/patches/anki-26.09.3.patch` | https://github.com/ankitects/anki | tag `26.09.3`, commit `29bb700b951e3f0c0cb69b77c0180fc1fe33e6ba` | AGPL-3.0-or-later (Anki's `LICENSE`) | the workspace (the bridge as a member, tokio without `signal`, size profiles, ring from `vendor/`); `rslib/Cargo.toml` (tokio's `signal` off on the Vita); `rslib/src/sync/http_server/mod.rs` (Ctrl-C cfg'd out on the Vita); `rslib/src/lib.rs` (`pub mod progress`); `rslib/src/error/network.rs` (an error keeps its causes); streamed full sync in `rslib/src/sync/http_client/{io_monitor,mod,full_sync}.rs` and `rslib/src/sync/collection/{download,upload}.rs` |
| `engine/rslib/patches/ring-0.17.14.patch` | https://crates.io/crates/ring/0.17.14 | 0.17.14 | ISC and OpenSSL-style (ring's `LICENSE`) | `build.rs`: the PS Vita added to the targets that get ring's ARM assembly (`linux32` format) |
| `engine/rslib/Cargo.lock` | Anki 26.09.3's `Cargo.lock` | as above | AGPL-3.0-or-later | the bridge's entry added; ring taken from the patched copy |

## Fetched at build time and checked by hash (`engine/rslib/build.sh setup`)

| What | URL | Hash | Licence |
| --- | --- | --- | --- |
| rustup-init 1.28.2 (x86_64 Linux) | https://static.rust-lang.org/rustup/archive/1.28.2/x86_64-unknown-linux-gnu/rustup-init | SHA-256 `20a06e644b0d9bd2fbdbfd52d42540bdde820ea7df86e92e533c073da0cdd43c` | MIT or Apache-2.0 |
| protoc 31.1 (x86_64 Linux) | https://github.com/protocolbuffers/protobuf/releases/download/v31.1/protoc-31.1-linux-x86_64.zip | SHA-256 `96553041f1a91ea0efee963cb16f462f5985b4d65365f3907414c360044d8065` (the hash Anki's build pins) | BSD-3-Clause |
| ring 0.17.14 crate | https://static.crates.io/crates/ring/ring-0.17.14.crate | SHA-256 `a4689e6c2294d81e88dc6261c768b63bc4fcdb852be6d1352498b114f61383b7` (Anki's Cargo.lock) | ISC and OpenSSL-style |
| Anki 26.09.3 | `git clone --depth 1 --branch 26.09.3 https://github.com/ankitects/anki.git`, commit checked | commit `29bb700b951e3f0c0cb69b77c0180fc1fe33e6ba` | AGPL-3.0-or-later |
| Rust 1.97.1, nightly-2026-10-11 (+ rust-src) | rustup | rustup's own signed manifests | MIT or Apache-2.0 |
| Every other crate | crates.io, as `engine/rslib/Cargo.lock` pins them (with their checksums) | Cargo.lock | each crate's own (webpki-roots: CDLA-Permissive-2.0; SQLite, in libsqlite3-sys: public domain; zstd, in zstd-sys: BSD-3-Clause) |

## Written for this project

`engine/rslib/bridge/` (the bridge and its C ABI, `csrc/sqlite_vfs.c`), `engine/rslib/driver/`,
`engine/rslib/tests/` and the scripts were written for this project (first on
bee-san/Rubi_for_vita's branch `exp/anki-sync-rust`) against rslib's public API. The VFS follows
SQLite's documented VFS interface, and its mutexes follow `mutex_unix.c`'s design; no SQLite
source was copied. No code was copied from AnkiDroid or Anki-Android-Backend (GPL-3.0 / AGPL-3.0):
their sync flow was read as a reference (the report, section 9).

## The app's screens (`src/app/`, `host/tests/`, `tools/`): vendored

| Path | Source | Version | Licence |
| --- | --- | --- | --- |
| `jsmn/jsmn.h`, `jsmn/LICENSE` | https://github.com/zserge/jsmn | commit `25647e692c7906b96ffd2b05ca54c097948e879c`, as `bee-san/Rubi_for_vita` vendors it | MIT (`jsmn/LICENSE`) |
| `acutest/include/acutest.h`, `acutest/LICENSE.md` (the host tests only) | https://github.com/mity/acutest | commit `31751b4089c93b46a9fd8a8183a695f772de66de`, as Rubi_for_vita vendors it | MIT (`acutest/LICENSE.md`) |

## The app's screens: pinned downloads (the Vita build: `tools/setup_vita_deps.py`)

| What | URL | SHA-256 | Licence |
| --- | --- | --- | --- |
| libvita2d (VitaSDK package) | https://github.com/vitasdk/packages/releases/download/master/libvita2d.tar.xz | `f2688386ca15e030450223812c65beea4d1ce930a79b8a99d04f99b55ab1a455` (Rubi_for_vita `tools/setup_settings_deps.py`'s pin) | MIT (https://github.com/xerpi/libvita2d) |

## The app's screens: copied or adapted from Rubi_for_vita (GPL-3.0-or-later)

From https://github.com/bee-san/Rubi_for_vita, commit `297530cc239cadfd328e064fa07af0899afc6f1e`
(main, 2026-10-19). Every copy has `afv_`, `AFV_` and `Afv` names for Rubi's `vjo_`, `VJO_` and `Vjo`.

| Here | There | Changes |
| --- | --- | --- |
| `src/app/utf.c`, `utf.h` | `core/utf.c`, `core/utf.h` | names |
| `src/app/json.c`, `json.h` | `core/json.c`, `core/json.h` | names; jsmn's include path |
| `src/app/linebreak.c`, `linebreak.h` | `core/linebreak.c`, `core/linebreak.h` | names; no `port.h` and no data-segment tables (those are the Shell plugin's) |
| `src/app/text_layout.c`, `text_layout.h` | `settings/text_layout.c`, `settings/text_layout.h` | names, include paths |
| `src/app/stick_scroll.h` | `core/stick_scroll.h` | names |
| `src/app/buttons.h`, `buttons_vita.c`, `buttons_vita.h` | `core/buttons.h`, `vita/buttons_vita.c`, `vita/buttons_vita.h` | names, include paths |
| `src/app/draw.c` | `settings/main.c` (`text`, `wrapped_text`, `centered_text`, `focus_card`, `badge`, `status_box`, `footer`, `header`; the colours and the tab geometry) | a module of their own; the app's title and four tabs |
| `src/app/text_entry.c`, `text_entry.h` | `settings/search.c` (the system keyboard's dialog and its UTF-16 conversion) | the keyboard's type, options, password mode and a byte bound; every buffer wiped |
| `src/app/shell_hold.c`, `shell_hold.h` | `settings/install.c` (`lock()`: `sceShellUtilLock` of the PS button and the power-off menu, `sceKernelPowerTick`) | a module of its own |
| `src/app/applog.c`, `applog.h` | `settings/applog.c` | the app's private `log.txt`, the local time on each line, a rotation at 1 MiB; no batches |
| `src/app/no_net.c` (the build with no engine) | `settings/no_net.c` (newlib's three SceNet calls defined to fail, so that an app with no network imports no SceNet) | the comment |
| `tools/check_app_imports.py` | `tools/check_offline_imports.py` (the import stub sections read from the ELF) | the engine's network libraries allowed, and required with the rslib engine |
| `host/tests/test_tmpdir.h` | `host/tests/test_tmpdir.h` | names |
| `host/tests/stubs/` | `host/tests/settings_stubs/` and `host/tests/vita_stubs/` (the SDK's boundary: libvita2d's drawing calls, the keyboard, the controls, `sceIo`) | one SDK for every test: POSIX threads behind the SDK's threads, memory blocks, the PS button lock, scripted keyboard replies, the faults a test asks for |

`src/app/account.c` (the account file) was written for this app, first as a draft for a Rubi page
that was never published (Rubi_for_vita #220 moved here).

## The app's screens: followed, not copied: AnkiDroid (GPL-3.0)

The sync questions follow AnkiDroid's (https://github.com/ankidroid/Anki-Android, commit
`099055ffafc6e66a1193b55fb847a9b2045d76ad`), adapted to the Vita; no code was copied:

- the flow (`AnkiDroid/src/main/java/com/ichi2/anki/Sync.kt`, `.../dialogs/SyncErrorDialog.kt`): a
  collection that cannot be merged asks which one to keep, and replacing the server's asks again; a
  clock that is off is named with the device's own time; a host key the server refuses is removed
  and the app asks to sign in again;
- the wording (`common/android/src/main/res/values/01-core.xml`): "Select collection to keep"
  (`sync_conflict_title_new`), "The collections can't be combined" (`sync_conflict_message_new`),
  "Replace collection" (`sync_conflict_replace_title`) and "Replace your collection on AnkiWeb with
  your collection from AnkiDroid?" (`sync_conflict_local_confirm_new`), here with the Vita and the
  server's host name. Unlike AnkiDroid, a download needs no second confirmation here: the Vita's copy
  has no reviews or edits of its own, and the inbox's notes stay in the inbox until the server has
  them (docs/interface.md), so they are added again after a download.
