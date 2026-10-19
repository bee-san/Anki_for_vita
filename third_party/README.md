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
