# Agent instructions

Anki for Vita is a standalone PS Vita app (title ID `ANKV00001`). It keeps a copy of an Anki
collection on the Vita and syncs it, with its media, with a sync server. It never reviews cards.
Other apps hand it notes through the file interface in [docs/interface.md](docs/interface.md).
The plan and the decisions are tracked in issue #1.

## This repository (binding)

- `bee-san/Anki_for_vita` is bee-san's private repository. Pass `-R bee-san/Anki_for_vita` to `gh`.
- Owner's rules (2026-10-19):
  - every pull request is a **draft** (`gh pr create --draft`);
  - no agent marks one ready or merges one, not even on an auditor's MERGE_OK;
  - no agent pushes to `main`. The initial skeleton was the only exception.
- One branch per change; small, coherent pull requests. A body says:
  - what changed;
  - what was verified, with the commands and their results;
  - what was not verified;
  - which pull request it builds on, if any.
- **CI evidence is local.** GitHub Actions may not run on this private repository, and it does not
  run on draft pull requests. `bash tools/local_ci.sh` runs CI's jobs (`ci/run.sh`), each in its
  pinned container (`ci/Dockerfile.<job>`, else `ci/Dockerfile`), on a clean export of a commit;
  Actions runs that same script. Its summary goes into the pull request body under "CI (local)".

## What the app is, and is not

- **A normal application.** It runs with a game's memory budget: 256 MiB of main memory and up to
  112 MiB of video memory on a retail console [SDK: Programming-Startup_Guide, cited in
  bee-san/Rubi_for_vita docs/vita-memory.md 6.1]. A game must close before it starts, so no game
  ever runs during a sync.
- **No reviewing.** No scheduler, no review or browse screens. Review data syncs through
  untouched.
- **Nothing client-specific.** The code knows no other app and no particular note type: no Rubi,
  no Lapis. Notes arrive only through the file interface (its inbox), and results leave through
  its outbox, its duplicate index and `status.json`.
  - That interface is a contract other apps build against. Change it only with its version
    number, `docs/interface.md` and its tests, in the same pull request.
- **Paths.**
  - The app's files: `ux0:data/Anki_for_vita/`.
  - Its private files (the account, its copy of the collection, media, logs): `private/` under
    that.
- **Code prefix:** `afv_` for functions, `AFV_` for macros, `Afv` for types.

## Security (binding)

- **HTTPS only.**
  - The whole certificate chain is verified, and the host name checked, against a pinned root set
    built from a pinned Mozilla bundle; a new release updates the set.
  - A self-hosted server's own CA may be added by the user in
    `ux0:data/Anki_for_vita/private/extra_roots.pem` (no client writes there). While extra roots are
    in use, the Account screen says so.
  - TLS 1.2 or later.
  - No option ever accepts an unverified certificate.
- **No plain HTTP on the Vita.** `http://` exists only in a host test build with
  `AFV_SYNC_ALLOW_HTTP`. A Vita build never has it, and the build checks this.
- **The password** goes to the server's `/sync/hostKey` once. It is never stored, never logged, and
  wiped after use.
- **The host key** (and the endpoint) are kept only in `private/account.json`, written atomically.
  Sign out removes it and every temporary or backup copy.
- **Logs and messages** never hold a password, host key, session key, user name, card field,
  vocabulary or media name. A server is named by its host name only.
- **The console's clock** decides certificate validity. A wrong clock is reported to the user,
  never worked around.

## Testing (binding)

- **No AnkiWeb, ever.** Never use, create or touch an AnkiWeb account, and never send anything to
  `ankiweb.net`. Test tools refuse any server that is not on the local machine.
- Integration tests run against:
  - a disposable local official sync server: the pinned `anki` package's
    `python -m anki.syncserver`;
  - a reference "desktop" client on Anki's own backend, which makes the scratch collections,
    reviews, edits, deletions and media.
- **No console runs while the owner has hardware paused.** Steps for a console go into issue #1
  as "to test on console". Vita3K is not evidence about a console.
- **Cite or mark.** Every number in docs and pull request bodies is one of:
  - measured, saying where (the host, or a console);
  - cited to a source;
  - marked as an estimate.

## Memory and storage

- **A sync's peak working memory is at most 64 MiB** [host-measured] for collections of up to
  50,000 notes with 20 MB of media.
  - Full uploads and downloads are streamed between the socket and files, or capped with a clear
    message.
  - Every large buffer is named and sized in the docs.
- **Threads.** A sync runs on a worker thread; the screen keeps drawing. Cancel stops it within a
  second or two of I/O. The PS button and the power-off menu are held for the sync's whole length.
- **Every file is written atomically:** a temporary file, flush, rename, then a sync of the memory
  card.
  - The Vita's collection is replaced only by a downloaded file that has been checked first.
  - A sync that stops at any point (cancel, an error, the power) leaves a consistent collection.
    The next sync converges, and no inbox note becomes two.

## Licences and copied code

- The code is GPL-3.0-or-later ([LICENSE](LICENSE)). If the app links Anki's rslib
  (AGPL-3.0-or-later), it becomes AGPL-3.0-or-later; `LICENSE` and the README change in that same
  pull request.
- Code may be copied or adapted from AnkiDroid (GPL-3.0), its backend Anki-Android-Backend and
  Anki's rslib (AGPL-3.0), bee-san/Rubi_for_vita (GPL-3.0) or anything else whose licence allows
  it. Record it in `third_party/README.md` in the same commit: the source repository, its commit,
  the paths, the licence and what was changed. The first change that brings in third-party code
  creates that file.
- A pinned dependency is recorded with its URL, version, SHA-256 and licence file.

## Code

- C99 for the app, built without warnings (`-Wall -Wextra`).
- Host tests run under ASan and UBSan.
- No recursion on data from the network or the memory card. Every length is checked before it is
  used.
