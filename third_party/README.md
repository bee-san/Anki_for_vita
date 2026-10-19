# Third-party code

Every file that came from another project, and every pinned download, with its source and licence.
This file lists the app's screens' share (branch `feat/app-ui`); the engine's branches add their own
rows, and a merge keeps both sides' rows.

## Vendored

| Path | Source | Version | Licence |
| --- | --- | --- | --- |
| `jsmn/jsmn.h`, `jsmn/LICENSE` | https://github.com/zserge/jsmn | commit `25647e692c7906b96ffd2b05ca54c097948e879c`, as `bee-san/Rubi_for_vita` vendors it | MIT (`jsmn/LICENSE`) |
| `acutest/include/acutest.h`, `acutest/LICENSE.md` (the host tests only) | https://github.com/mity/acutest | commit `31751b4089c93b46a9fd8a8183a695f772de66de`, as Rubi_for_vita vendors it | MIT (`acutest/LICENSE.md`) |
| `bearssl/inc/*.h`, `bearssl/LICENSE.txt` (the headers only: `src/core/tls.h` includes them) | https://www.bearssl.org/git/BearSSL | commit `7bea48e5e850ab4cafbe68d3765cdaba13a86d6f`, as this repository's branch `exp/engine-c` (`b3143b1`) vendors it | MIT (`bearssl/LICENSE.txt`) |

## Pinned downloads (the Vita build: `tools/setup_vita_deps.py`)

| What | URL | SHA-256 | Licence |
| --- | --- | --- | --- |
| libvita2d (VitaSDK package) | https://github.com/vitasdk/packages/releases/download/master/libvita2d.tar.xz | `f2688386ca15e030450223812c65beea4d1ce930a79b8a99d04f99b55ab1a455` (Rubi_for_vita `tools/setup_settings_deps.py`'s pin) | MIT (https://github.com/xerpi/libvita2d) |

## The engine's API, until the engine's branch is merged

| Here | From | Changes |
| --- | --- | --- |
| `src/core/engine.h`, `arena.h`, `arena.c`, `port.h`, `netio.h`, `sync.h`, `col.h`, `jstream.h`, `http.h`, `tls.h`, `zstdio.h`, `errors.h` | this repository, branch `exp/engine-c`, commit `b3143b1` (`src/core/`) | none: the same bytes, so that the app's screens build against the engine's contract before the engine lands; the engine's branch brings the same files |

## Copied or adapted from Rubi_for_vita (GPL-3.0-or-later)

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
| `host/tests/test_tmpdir.h` | `host/tests/test_tmpdir.h` | names |
| `host/tests/stubs/` | `host/tests/settings_stubs/` and `host/tests/vita_stubs/` (the SDK's boundary: libvita2d's drawing calls, the keyboard, the controls, `sceIo`) | one SDK for every test: POSIX threads behind the SDK's threads, memory blocks, the PS button lock, scripted keyboard replies, the faults a test asks for |

`src/app/account.c` (the account file) was written for this app, first as a draft for a Rubi page
that was never published (Rubi_for_vita #220 moved here).

## Followed, not copied: AnkiDroid (GPL-3.0)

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
