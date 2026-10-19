# Agent instructions

Anki for Vita is a standalone PS Vita app (title ID `ANKV00001`). It keeps a copy of an Anki
collection on the Vita and syncs it, with its media, with a sync server. It never reviews cards.
Other apps hand it notes through the file interface in [docs/interface.md](docs/interface.md).
The plan and the decisions are tracked in issue #1, which stays open: pull requests say "Refs #1",
never "Closes" or "Fixes", and no agent closes it.

## This repository (binding)

- `bee-san/Anki_for_vita` is bee-san's private repository. Pass `-R bee-san/Anki_for_vita` to `gh`.
- Owner's rules (2026-10-19):
  - no branch is deleted (the engine race's fallback, `exp/engine-c`, among them);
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

- **A normal application.** It runs with a game's memory budget: 282 MiB of main memory (256 MiB
  ordinary and 26 MiB physically contiguous) and up to 112 MiB of video memory on a retail console
  [SDK: Programming-Startup_Guide, cited in bee-san/Rubi_for_vita docs/vita-memory.md 6.1]. The
  console runs one normal application at a time, so a game closes before this app starts and no
  game runs during a sync [inference from the Vita's one-application rule, which Rubi's
  docs/vita-memory.md 5.4 describes; to test on a console].
  - That is not a guarantee that nothing else runs. A system application (the Rubi app is one)
    starts beside a suspended game or app instead of ending it [source: bee-san/Rubi_for_vita
    docs/vita-memory.md 5.4], and plugins (Rubi's Shell plugin) run all the time, so a client may
    read or write `ux0:data/Anki_for_vita/` while a sync runs. docs/interface.md's writing rules
    are made for that.
- **No reviewing.** No scheduler, no review or browse screens. Review data syncs through
  untouched.
- **Nothing client-specific.** The code knows no other app and no particular note type: no Rubi,
  no Lapis. Notes arrive only through the file interface (its inbox), and results leave through
  its outbox, its duplicate index and `status.json`.
  - That interface is a contract other apps build against. Change it only together with
    `docs/interface.md` and its tests, in the same pull request. Until version 1 is frozen (issue
    #1 records when), a change keeps the number 1 and is listed in issue #1; after the freeze, a
    change that a version-1 reader would misread takes a new number.
- **Paths.**
  - The app's files: `ux0:data/Anki_for_vita/`.
  - Its private files (the account, its copy of the collection, media, logs): `private/` under
    that. "Private" is a convention between apps, not a protection: on a console with homebrew,
    any app can read and write `ux0:data/`, `private/` included (the host key and the collection)
    [inference: HENkaku's unsafe homebrew have no file-system sandbox; to test on a console]. The
    docs say so where it matters to the user.
- **Code prefix:** `afv_` for functions, `AFV_` for macros, `Afv` for types.

## Security (binding)

- **HTTPS only.**
  - The whole certificate chain is verified, and the host name checked, against a pinned root set
    built from a pinned Mozilla bundle; a new release updates the set.
  - A self-hosted server's own CA, in `ux0:data/Anki_for_vita/private/extra_roots.pem`: any app
    can write that file, so it is never trusted because it is there. It is off by default. The
    user turns it on in the app for one server: the Account screen shows the CA's subject and
    SHA-256 fingerprint, and `account.json` then records the file's SHA-256 and that server's host
    name. The CA is used for that host name only, never for `ankiweb.net` or any host under it,
    and it does not carry over when a server redirects the account to another host. A file whose
    SHA-256 has changed is refused until the user confirms it again. The pin protects against a
    CA file dropped into `private/`; it cannot protect against an app that also rewrites
    `account.json`, which could change the endpoint itself.
  - TLS 1.2 or later.
  - No option ever accepts an unverified certificate.
- **No plain HTTP on the Vita.** `http://` exists only in a host test build with
  `AFV_SYNC_ALLOW_HTTP`. A Vita build never has it, and the build checks this.
- **The password** goes to the server's `/sync/hostKey` once. It is never stored, never logged, and
  wiped after use: the app's copies, the bridge's and rslib's login request (the compression and
  TLS libraries' internal buffers are freed, not wiped: docs/engine-rslib.md, "TLS").
- **The host key** (and the endpoint) are kept only in `private/account.json`, written atomically.
  Sign out removes it and every temporary or backup copy.
- **No log line, and no file outside `private/`,** holds a password, host key, session key, user
  name, card field, vocabulary or media name. A server is named by its host name only. The one
  exception, by design, is a duplicate index: 64-bit hashes of the key fields a client asked for,
  which any app can test a word against (docs/interface.md, "Security"). In
  `private/`, `account.json` holds the endpoint, the host key, the user name (shown on the Account
  screen) and the extra-root pin, if any.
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
- **Cite or mark.** Every number, and every claim about how the console behaves, in docs and pull
  request bodies is one of:
  - measured, saying where (the host, or a console);
  - cited to a source;
  - marked as an estimate or an inference ("to test on a console").

## How syncing works: AnkiDroid is the reference

How a sync behaves follows AnkiDroid ([Anki-Android](https://github.com/ankidroid/Anki-Android)'s
sync flow over its Rust backend, [Anki-Android-Backend](https://github.com/ankidroid/Anki-Android-Backend)):
signing in and keeping the host key, the full-sync direction question, conflicts and errors and
what the user is told, media after the collection, and a server's redirect to a new endpoint,
which is stored and used from then on. Where this app differs (it never reviews; it takes notes
from other apps), the docs say so.

## Memory and storage

- **A sync's peak working memory is at most 64 MiB** [budget: issue #1's pre-registered rule; its
  test is a host measurement] for collections of up to 50,000 notes with 20 MB of media. The peak
  must not grow with the collection (the rslib bridge's measurements on the host, in issue #1's
  decision, show it flat from 1,000 to 50,000 notes), so
  a larger collection stays within it; a step whose memory does grow with its input (one note, one
  media file, a note type) has a documented cap and a clear message.
  - Full uploads and downloads are streamed between the socket and files, or capped with a clear
    message.
  - Every large buffer is named and sized in the docs.
- **Threads.** A sync runs on a worker thread; the screen keeps drawing. Cancel stops it within a
  second or two of I/O. The PS button and the power-off menu are held for the sync's whole length.
- **Every file is written atomically:** a temporary file, flush, rename, then a sync of the memory
  card. A file that replaces another (`account.json`, the outbox, `status.json`) follows
  docs/interface.md's `.old` rule, because the Vita's `sceIoRename` refuses an existing name.
  - The Vita's collection is replaced only by a downloaded file that has been checked first.
  - A sync that stops at any point (cancel, an error, the power) leaves a consistent collection.
    The next sync converges, and no inbox note becomes two.

## Licences and copied code

- The app links Anki's rslib, so it is AGPL-3.0-or-later ([LICENSE](LICENSE); the README says
  why). Code copied or adapted from rslib (AGPL-3.0) or from Anki-Android-Backend (its own code is
  GPL-3.0, but it wraps AGPL-3.0 rslib, and the owner's rule of 2026-10-19 counts copying from it
  as AGPL) keeps it so. GPL-3.0 code (AnkiDroid, Rubi) may still be copied in: GPL-3.0 code
  combines with AGPL-3.0 code (section 13 of each), and the whole stays AGPL-3.0-or-later.
- Code may be copied or adapted from AnkiDroid (GPL-3.0), its backend Anki-Android-Backend and
  Anki's rslib (AGPL-3.0), bee-san/Rubi_for_vita (GPL-3.0) or anything else whose licence allows
  it. Record it in `third_party/README.md` in the same commit: the source repository, its commit,
  the paths, the licence and what was changed. The first change that brings in third-party code
  creates that file.
- A pinned dependency is recorded with its URL, version, SHA-256 and licence file.

## Code

- C code written in this repository is C99, built without warnings (`-Wall -Wextra`), and parses
  data from the network or the memory card without recursion, checking every length before it is
  used. Its host tests run under ASan and UBSan.
- Rust code (an engine bridge) keeps `unsafe` to its C boundary, never lets a panic cross it
  (`panic = "abort"`, or caught at the boundary), and parses data only with a library's bounded
  recursion (for example serde_json's 128-level limit).
- Third-party code keeps its own style; how it is built and checked is in its pull request.
