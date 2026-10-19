#!/usr/bin/env bash
# engine/rslib/ci/prefetch.sh DEST: everything the bridge's build downloads, fetched once into DEST
# when a CI image is built (ci/Dockerfile.rslib-host, ci/Dockerfile.rslib-vita), so that the CI jobs
# themselves run with no network (tools/local_ci.sh: --network none) and nothing in them can reach
# the internet, AnkiWeb included:
#   - DEST/anki: Anki 26.09.3, cloned at its tag (commit 29bb700b checked), unpatched;
#   - DEST/ring-0.17.14.crate: ring 0.17.14, its SHA-256 the one Anki's Cargo.lock has;
#   - DEST/cargo: a CARGO_HOME with every crate engine/rslib/Cargo.lock names (`cargo fetch
#     --locked`, each download checked against the lock's SHA-256; the one git crate at its locked
#     commit), for every target; and the crates Rust's standard library depends on, as the
#     nightly's rust-src locks them (library/Cargo.lock), which -Z build-std fetches from crates.io
#     for the Vita build.
# engine/rslib/build.sh takes them with AFV_PREFETCH=DEST (and then runs cargo offline). Inputs:
# this directory's ../Cargo.lock, ../patches/ and ../bridge/Cargo.toml (the Dockerfiles COPY just
# those, so the image changes only when they do), and the toolchain at AFV_TOOLCHAIN
# (ci/install-toolchain.sh's). Needs git, curl, patch and sha256sum.
set -euo pipefail
DEST=${1:?usage: prefetch.sh DEST}
HERE=$(cd "$(dirname "$0")/.." && pwd)
TOOLCHAIN=${AFV_TOOLCHAIN:?AFV_TOOLCHAIN: where ci/install-toolchain.sh put the toolchain}
ANKI_TAG=26.09.3
ANKI_COMMIT=29bb700b951e3f0c0cb69b77c0180fc1fe33e6ba
RING_SHA256=a4689e6c2294d81e88dc6261c768b63bc4fcdb852be6d1352498b114f61383b7
mkdir -p "$DEST"
DEST=$(cd "$DEST" && pwd)
export RUSTUP_HOME=$TOOLCHAIN/rustup CARGO_HOME=$DEST/cargo PATH=$TOOLCHAIN/cargo/bin:$PATH
export RUSTUP_AUTO_INSTALL=0 CARGO_NET_RETRY=5 CARGO_NET_GIT_FETCH_WITH_CLI=false
rm -rf "$DEST/anki"
git clone -q --depth 1 --branch "$ANKI_TAG" https://github.com/ankitects/anki.git "$DEST/anki"
[ "$(git -C "$DEST/anki" rev-parse HEAD)" = "$ANKI_COMMIT" ] || { echo "prefetch: anki $ANKI_TAG is not $ANKI_COMMIT" >&2; exit 1; }
curl -sSfL --retry 3 -o "$DEST/ring-0.17.14.crate" https://static.crates.io/crates/ring/ring-0.17.14.crate
echo "$RING_SHA256  $DEST/ring-0.17.14.crate" | sha256sum -c -
# a scratch copy of the workspace as build.sh setup makes it, for cargo to resolve the lock
ws=$(mktemp -d)
trap 'rm -rf "$ws"' EXIT
cp -a "$DEST/anki" "$ws/anki"
git -C "$ws/anki" apply "$HERE/patches/anki-$ANKI_TAG.patch"
cp "$HERE/Cargo.lock" "$ws/anki/Cargo.lock"
mkdir -p "$ws/anki/afv_bridge/src" "$ws/anki/afv_vendor"
cp "$HERE/bridge/Cargo.toml" "$ws/anki/afv_bridge/Cargo.toml"
: > "$ws/anki/afv_bridge/src/lib.rs"
tar -xzf "$DEST/ring-0.17.14.crate" -C "$ws/anki/afv_vendor"
patch -s -d "$ws/anki/afv_vendor/ring-0.17.14" -p1 < "$HERE/patches/ring-0.17.14.patch"
(cd "$ws/anki" && cargo +1.97.1 fetch --locked < /dev/null)
sysroot=$(rustc +nightly-2026-10-11 --print sysroot)
cargo +nightly-2026-10-11 fetch --locked --manifest-path "$sysroot/lib/rustlib/src/rust/library/Cargo.toml" < /dev/null
# the registry's crate files and index cache, and the git crate, for any user (CI jobs run as the
# calling user): cargo takes its lock files there and unpacks crates beside them
chmod -R a+rwX "$DEST"
du -sh "$DEST/anki" "$DEST/cargo" | sed 's/^/prefetch: /'
