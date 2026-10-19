# Third-party code

Every file that came from another project, and every pinned dependency, with its source, its
version, what pins it and its licence. The app is AGPL-3.0-or-later ([LICENSE](../LICENSE)) because
it links Anki's rslib (README, "Licence").

## The rslib engine (`engine/rslib/`, docs/engine-rslib.md)

`engine/rslib/build.sh setup` fetches each of these and checks it by hash before the build uses it
(in CI, `engine/rslib/ci/prefetch.sh` does so when the job's image is built, and the job runs with
no network).
Anki is cloned at its tag and its commit is checked; the toolchain is installed by
`engine/rslib/ci/install-toolchain.sh`; every crate comes from crates.io as
`engine/rslib/Cargo.lock` pins it (Anki 26.09.3's own `Cargo.lock` plus the bridge's entries), and
`cargo fetch --locked` checks each download against the lock's SHA-256.

### Built into the app (the Vita build links them)

| What | Version | Source | Pinned by | Licence |
| --- | --- | --- | --- | --- |
| Anki's rslib (crates `anki`, `anki_i18n`, `anki_io`, `anki_proto`; English text only) | tag `26.09.3`, commit `29bb700b951e3f0c0cb69b77c0180fc1fe33e6ba` | https://github.com/ankitects/anki | the commit, checked after the clone (`build.sh`) | AGPL-3.0-or-later (Anki's `LICENSE`; parts contributed under BSD-3-Clause, see its `CONTRIBUTORS`) |
| ring (with its C and assembly: `ring_core_0_17_14_*`) | 0.17.14 | https://static.crates.io/crates/ring/ring-0.17.14.crate | SHA-256 `a4689e6c2294d81e88dc6261c768b63bc4fcdb852be6d1352498b114f61383b7` (Anki's `Cargo.lock`), checked by `build.sh` | Apache-2.0 AND ISC (its `LICENSE`, `LICENSE-BoringSSL`, `LICENSE-other-bits`) |
| rustls | 0.23.45 | crates.io | `Cargo.lock`, SHA-256 `0d41d731c7d2f962d1ccc364cec258de3c0e93b38c2fb3ba97ac74513048d634` | Apache-2.0 OR ISC OR MIT |
| rustls-webpki (certificate chain and host name checks) | 0.103.15 | crates.io | `Cargo.lock`, `f3c3cf1d8b1e7d4927e2d154c3fcb02979afb9939629c62cd9048d4f07b60ac2` | ISC |
| webpki-roots (Mozilla's root set, compiled in) | 1.0.2 | crates.io | `Cargo.lock`, `7e8983c3ab33d6fb807cfcdad2491c4ea8cbc8ed839181c7dfd9c67c83e261b2` | CDLA-Permissive-2.0 |
| reqwest (HTTP client; `rustls-tls-webpki-roots`, `rustls-tls-manual-roots`) | 0.12.23 | crates.io | `Cargo.lock`, `d429f34c8092b2d42c7c93cec323bb4adeb7c67698f70839adec842ec10c7ceb` | MIT OR Apache-2.0 |
| rustls-pemfile (the extra roots' PEM file, for the bridge's own verifier) | 2.2.0 | crates.io | `Cargo.lock` | Apache-2.0 OR ISC OR MIT |
| hyper / hyper-util / hyper-rustls / tokio-rustls | 1.7.0 / 0.1.16 / 0.27.7 / 0.26.2 | crates.io | `Cargo.lock`: `eb3aa54a…`, `8d9b0527…`, `e3c93eb6…`, `8e727b36…` | MIT / MIT / Apache-2.0 OR ISC OR MIT / MIT OR Apache-2.0 |
| tokio (current-thread runtime, without `signal` on the Vita) / mio | 1.47.1 / 1.0.4 | crates.io | `Cargo.lock`: `89e49afd…`, `78bed444…` | MIT / MIT |
| SQLite (bundled C, built with `SQLITE_OS_OTHER` and the bridge's VFS for the Vita) | 3.49.2, inside libsqlite3-sys 0.34.0 (rusqlite 0.36.0) | crates.io | `Cargo.lock`: libsqlite3-sys `91632f3b4fb6bd1d72aa3d78f41ffecfcf2b1a6648d8c241dbe7dbfaf4875e15`, rusqlite `3de23c33…` | SQLite: public domain; the crates: MIT |
| zstd (bundled C) | 1.5.7, inside zstd-sys 2.0.15+zstd.1.5.7 (zstd 0.13.3, zstd-safe 7.2.4) | crates.io | `Cargo.lock`: zstd-sys `eb81183ddd97d0c74cedf1d50d85c8d08c1b8b68ee863bdee9e706eedba1a237` | zstd: BSD-3-Clause (dual BSD-3-Clause / GPL-2.0-only; used under BSD); the crates: MIT, MIT OR Apache-2.0 |
| serde_json (the schema-11 note type reader) | 1.0.143 | crates.io | `Cargo.lock`, `d401abef…` | MIT OR Apache-2.0 |
| The other crates the Vita build links (284 in all, the ones above included: regex, prost, zip, zlib-rs, flate2, futures, …) | each as `Cargo.lock` pins it | crates.io, and one git crate: `percent-encoding-iri` from https://github.com/ankitects/rust-url (Anki's own pin) | `Cargo.lock`: each crate's SHA-256, the git crate's commit `bb930b8d089f4d30d7d19c12e54e66191de47b88`; names, versions, licences and pins in `engine/rslib/licences-vita.tsv` (`build.sh licences`, from `cargo tree`) | each crate's own: permissive (MIT, Apache-2.0, ISC, BSD-2/3-Clause, 0BSD, Zlib, Unicode-3.0, CC0-1.0, BSL-1.0, Unlicense, CDLA-Permissive-2.0), apart from Anki's AGPL-3.0-or-later and four with file-level copyleft that AGPL-3.0 code may link (MPL-2.0 section 3.3): cssparser, dtoa-short and option-ext (MPL-2.0), priority-queue (LGPL-3.0-or-later OR MPL-2.0, taken under MPL-2.0) |
| Rust's standard library (core, alloc, std, std_detect, unwind, panic_abort, compiler_builtins), built from rust-src with `-Z build-std` | nightly-2026-10-11 (rustc 1.101.0-nightly 6f5da406b) | rustup | `install-toolchain.sh`: rustup's signed channel manifest of that date | MIT OR Apache-2.0 |
| The crates that standard library depends on, compiled for the Vita: addr2line 0.27.1, adler2 2.0.1, cfg-if 1.0.4, gimli 0.34.0, hashbrown 0.17.1, libc 0.2.189, memchr 2.8.3, miniz_oxide 0.9.1, object 0.39.1, rustc-demangle 0.1.28 (`-Z build-std` also compiles getopts 0.2.24 and rustc-literal-escaper 0.0.8, for the `test` and `proc_macro` crates; getopts 0.2.24 is in the bridge's own graph too, `licences-vita.tsv`) | as listed | crates.io | rust-src's `library/Cargo.lock` with their SHA-256 (fetched with `cargo fetch --locked`; in CI by `engine/rslib/ci/prefetch.sh`) | MIT OR Apache-2.0 (memchr: Unlicense OR MIT; miniz_oxide: MIT OR Zlib OR Apache-2.0; adler2: 0BSD OR MIT OR Apache-2.0) |
| newlib, the VitaSDK's C library and its stub libraries | VitaSDK in `vitasdk/vitasdk:2026.08` (`sha256:fd82d88ff456d118eef16533ebf9a3a6ae0e292684fb8a3a35f15f0707b4692d`) | https://hub.docker.com/r/vitasdk/vitasdk | the image digest (`ci/Dockerfile.rslib-vita`) | newlib: BSD-style and others (its `COPYING.NEWLIB`); VitaSDK's stubs: MIT |

### Patches to other projects' code (the patch files carry their context lines)

| Path | Applies to | Licence | What it changes |
| --- | --- | --- | --- |
| `engine/rslib/patches/anki-26.09.3.patch` | Anki 26.09.3 (`29bb700b`) | AGPL-3.0-or-later, as Anki | the workspace (the bridge as a member; ring from `afv_vendor/`, outside the members; tokio without `signal`; the `vita-z`/`vita-s` profiles); `rslib/Cargo.toml` (tokio's `signal` off on the Vita); `rslib/src/sync/http_server/mod.rs` (Ctrl-C cfg'd out on the Vita); `rslib/src/lib.rs` (`pub mod progress`); `rslib/src/media/files.rs` (`normalize_filename` public; media files written atomically, and a downloaded one streamed); `rslib/src/error/network.rs` (an error keeps its causes); streamed full sync, and the step progress before a full sync's integrity check and VACUUM, in `rslib/src/sync/http_client/{io_monitor,mod,full_sync}.rs` and `rslib/src/sync/collection/{download,upload}.rs`; streamed media downloads in `rslib/src/sync/media/{download,syncer}.rs`; replies held in memory capped at 16 MiB, no redirect but rslib's 308, request bodies and the login's password copy zeroed (`io_monitor.rs`, `login.rs`); the client's zstd window capped (`rslib/src/sync/request/header_and_stream.rs`). docs/engine-rslib.md lists each with its reason. |
| `engine/rslib/patches/ring-0.17.14.patch` | ring 0.17.14 | Apache-2.0 AND ISC, as ring | `build.rs`: the PS Vita added to the targets that get ring's ARM assembly (`linux32` format) |
| `engine/rslib/Cargo.lock` | Anki 26.09.3's `Cargo.lock` | AGPL-3.0-or-later | the bridge's entry added (with its dependency edges); ring taken from the patched copy |

### Tools, not in the app (build and test only)

| What | Version | Source | Hash | Licence |
| --- | --- | --- | --- | --- |
| rustup-init (x86_64 Linux) | 1.28.2 | https://static.rust-lang.org/rustup/archive/1.28.2/x86_64-unknown-linux-gnu/rustup-init | SHA-256 `20a06e644b0d9bd2fbdbfd52d42540bdde820ea7df86e92e533c073da0cdd43c` | MIT OR Apache-2.0 |
| Rust (host builds, Anki's build scripts) | 1.97.1 (Anki's `rust-toolchain.toml`) | rustup | rustup's signed manifests | MIT OR Apache-2.0 |
| protoc (x86_64 Linux; compiles Anki's `.proto` files) | 31.1 | https://github.com/protocolbuffers/protobuf/releases/download/v31.1/protoc-31.1-linux-x86_64.zip | SHA-256 `96553041f1a91ea0efee963cb16f462f5985b4d65365f3907414c360044d8065` (the hash Anki's build pins) | BSD-3-Clause |
| The anki Python package (the tests' sync server and reference client, `tests/infra`) | 26.9.3 | PyPI | `ci/requirements-anki.txt` (hashes) | AGPL-3.0-or-later |

## The engine's C layer (`src/core/`, `src/vita/`, `host/`, `vita/`; docs/engine.md)

| Path | From | Licence | Changes |
| --- | --- | --- | --- |
| `src/core/arena.c`, `src/core/arena.h` | bee-san/Rubi_for_vita, commit `297530c`, `core/arena.c` and `core/arena.h` | GPL-3.0 (bee-san's own code), combined with this AGPL-3.0-or-later app as GPL-3.0's section 13 allows | the prefixes only: `vjo_` → `afv_`, `VJO_` → `AFV_`, `Vjo` → `Afv` |

| `src/core/nfc_qc.h` (generated by `tools/gen_nfcqc.py`) | Unicode 15.0.0's NFC quick check: the code points NFC changes on their own, and the second code points of its primary composites, as Python 3.12.3's `unicodedata` holds them | Unicode License v3 (the data) | the code points only, as sorted ranges |
| `src/core/casefold.h` (generated by `tools/gen_casefold.py`) | Unicode 15.0.0's full case folding (`CaseFolding.txt`, statuses C and F), as Python 3.12.3's `unicodedata` holds it | Unicode License v3 (the data) | the mappings only, as two sorted C tables |

The rest of the C layer was written for this project, under AGPL-3.0-or-later:

- `src/core/` (`engine`, `inbox`, `names`, `fs`, `jstream`, `roots`, `store_rslib`, `index_rslib`,
  `errors.h`, `port.h`, `store.h`), first on this repository's `exp/engine-c` and then over the bridge;
- `src/core/account.c` and `account.h` (the account file), moved here from `feat/app-ui`'s `src/app/account.c`
  and `host/tests/test_account.c` (anki-sync-ui; written for this app, first as a draft for a Rubi page, no
  code from elsewhere). They now run over `AfvFs` instead of sceIo, use the `.old` rule instead of a `.bak`,
  hold the extra-roots pin, and keep no `last_sync`. Their tests are ported into `tests/unit/test_core.c`;
- `src/vita/`, `host/`, `vita/`;
- `tests/unit/` and `tests/engine/`. The test CA in `tests/unit/test_core.c` was generated for that test
  with `openssl req -x509`.

It calls `src/index/` (written for this project on `feat/dup-index`). AnkiDroid's `Sync.kt` was read as
a reference for the sync flow; no code was copied from it.

## Written for this project

`engine/rslib/bridge/` (the bridge and its C ABI; `csrc/sqlite_vfs.c`, the SQLite VFS for the
Vita), `engine/rslib/driver/`, `engine/rslib/tests/`, `engine/rslib/ci/` and the scripts were
written for this project (first on bee-san/Rubi_for_vita's branch `exp/anki-sync-rust`) against
rslib's public API, under AGPL-3.0-or-later. The VFS follows SQLite's documented VFS interface, and
its mutexes follow `mutex_unix.c`'s design; no SQLite source was copied. The bridge's `unicase`
collation for `rsl_open`'s check of a recovered download is rslib's one-line comparison
(`rslib/src/storage/sqlite.rs`, `unicase_compare`, Anki 26.09.3, AGPL-3.0-or-later), with the same
crate. No code was copied from
AnkiDroid or Anki-Android-Backend (GPL-3.0 / AGPL-3.0): their sync flow was read as a reference.
