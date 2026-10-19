#!/usr/bin/env bash
# engine/rslib/ci/install-toolchain.sh DEST: the bridge's pinned toolchain, installed into DEST and
# nowhere else (no profile or PATH is changed):
#   - rustup-init 1.28.2, its SHA-256 checked;
#   - Rust 1.97.1, as Anki 26.09.3's rust-toolchain.toml asks (the host build, Anki's build scripts);
#   - nightly-2026-10-11 with rust-src: the Vita (armv7-sony-vita-newlibeabihf) is a Tier-3 target,
#     built with -Z build-std (the toolchains' files are checked by rustup against the signed
#     channel manifests of those dates);
#   - protoc 31.1 (rslib's build compiles Anki's .proto files), its SHA-256 the one Anki's own build
#     pins.
# Layout: DEST/rustup (RUSTUP_HOME), DEST/cargo/bin (the rustup proxies: cargo, rustc), DEST/protoc
# (bin/protoc). engine/rslib/build.sh setup runs it; so do ci/Dockerfile.rslib-host and
# ci/Dockerfile.rslib-vita. Needs bash, curl, python3 and sha256sum. Idempotent.
set -euo pipefail
DEST=${1:?usage: install-toolchain.sh DEST}
RUSTUP_VERSION=1.28.2
RUSTUP_SHA256=20a06e644b0d9bd2fbdbfd52d42540bdde820ea7df86e92e533c073da0cdd43c
HOST_TOOLCHAIN=1.97.1
VITA_TOOLCHAIN=nightly-2026-10-11
PROTOC_VERSION=31.1
PROTOC_SHA256=96553041f1a91ea0efee963cb16f462f5985b4d65365f3907414c360044d8065
mkdir -p "$DEST"
DEST=$(cd "$DEST" && pwd)
export RUSTUP_HOME=$DEST/rustup CARGO_HOME=$DEST/cargo
if [ ! -x "$CARGO_HOME/bin/rustup" ]; then
    curl -sSfL --retry 3 -o "$DEST/rustup-init" \
        "https://static.rust-lang.org/rustup/archive/$RUSTUP_VERSION/x86_64-unknown-linux-gnu/rustup-init"
    echo "$RUSTUP_SHA256  $DEST/rustup-init" | sha256sum -c -
    chmod +x "$DEST/rustup-init"
    "$DEST/rustup-init" -y --no-modify-path --profile minimal --default-toolchain none < /dev/null
    rm -f "$DEST/rustup-init"
fi
"$CARGO_HOME/bin/rustup" toolchain install "$HOST_TOOLCHAIN" --profile minimal < /dev/null
"$CARGO_HOME/bin/rustup" toolchain install "$VITA_TOOLCHAIN" --profile minimal -c rust-src < /dev/null
if [ ! -x "$DEST/protoc/bin/protoc" ]; then
    curl -sSfL --retry 3 -o "$DEST/protoc.zip" \
        "https://github.com/protocolbuffers/protobuf/releases/download/v$PROTOC_VERSION/protoc-$PROTOC_VERSION-linux-x86_64.zip"
    echo "$PROTOC_SHA256  $DEST/protoc.zip" | sha256sum -c -
    rm -rf "$DEST/protoc"
    python3 -c 'import sys, zipfile; zipfile.ZipFile(sys.argv[1]).extractall(sys.argv[2])' "$DEST/protoc.zip" "$DEST/protoc"
    chmod +x "$DEST/protoc/bin/protoc"
    rm -f "$DEST/protoc.zip"
fi
"$CARGO_HOME/bin/rustc" +"$HOST_TOOLCHAIN" -V
"$CARGO_HOME/bin/rustc" +"$VITA_TOOLCHAIN" -V
"$DEST/protoc/bin/protoc" --version
