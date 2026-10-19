#!/usr/bin/env bash
# engine/rslib/build.sh: Anki's own engine (rslib, Anki 26.09.3) behind the small C ABI in
# bridge/include/afv_rslib.h, for the host and for the PS Vita (#220 option A, a feasibility
# prototype). Reproduces every build and test from a fresh checkout of this repository.
#
#   WORK=/big/dir bash engine/rslib/build.sh STEP...
#
# Steps (each needs the ones before it once; all are idempotent):
#   setup      rustup 1.28.2 (sha256-checked) with Rust 1.97.1 (Anki's rust-toolchain.toml) and
#              nightly-2026-10-11 + rust-src (the Vita is Tier 3: -Z build-std), protoc 31.1
#              (sha256 as Anki's build pins it), Anki 26.09.3 (tag, commit 29bb700b checked)
#              patched with patches/anki-26.09.3.patch, this bridge as a member of Anki's
#              workspace with the Cargo.lock in this directory, ring 0.17.14 vendored and
#              patched (patches/ring-0.17.14.patch). Installs nothing outside WORK.
#   host       the staticlib for x86_64 (release, the counting allocator on) and the C test
#              driver (driver/rsl_driver.c) and heapcount.so, in WORK/host
#   host-vfs   the same with the Vita's SQLite VFS (SQLITE_OS_OTHER, bridge/csrc/sqlite_vfs.c),
#              in WORK/host-vfs
#   vita       the staticlib for armv7-sony-vita-newlibeabihf with the vita-z and vita-s profiles
#              (opt-level z / s, lto fat, codegen-units 1, panic abort)
#   vita-link  each linked with the C driver (driver/vita_main.c) into a Vita ELF, velf and SELF
#              (vita-elf-create, vita-make-fself -c: a normal application, as Anki for Vita is);
#              sizes, segments and import libraries in WORK/vita/<profile>/report.txt
#   test       tests/host_correctness.sh against a fresh local sync server (both host builds)
#   ram        tests/ram.sh (host memory for 1k/10k/50k-note collections)
#
# Environment: WORK (default <repo>/build/rslib_vita), VITASDK (default: the fleet's
# shared VitaSDK; CI's is vitasdk/vitasdk:2026.08), INFRA (the anki-sync test infra's infra.sh),
# JOBS (default 5). The test servers are local and disposable: nothing here talks to AnkiWeb.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
WORK=${WORK:-$ROOT/build/rslib_vita}
JOBS=${JOBS:-5}
VITASDK=${VITASDK:-/local/home/skerraut/herd-vita-ocr/shared/artifacts/vita-memory-deep/vitasdk}
INFRA=${INFRA:-/local/home/skerraut/herd-vita-ocr/shared/artifacts/anki-sync/testinfra/infra.sh}
ANKI_TAG=26.09.3
ANKI_COMMIT=29bb700b951e3f0c0cb69b77c0180fc1fe33e6ba
ANKI_GIT=${ANKI_GIT:-https://github.com/ankitects/anki.git}
RUSTUP_VERSION=1.28.2
RUSTUP_SHA256=20a06e644b0d9bd2fbdbfd52d42540bdde820ea7df86e92e533c073da0cdd43c
HOST_TOOLCHAIN=1.97.1
VITA_TOOLCHAIN=nightly-2026-10-11
PROTOC_SHA256=96553041f1a91ea0efee963cb16f462f5985b4d65365f3907414c360044d8065
# ring 0.17.14 as Anki 26.09.3's Cargo.lock pins it (its checksum there)
RING_SHA256=a4689e6c2294d81e88dc6261c768b63bc4fcdb852be6d1352498b114f61383b7
VITA_TARGET=armv7-sony-vita-newlibeabihf
# SQLite for the Vita: no Unix VFS (bridge/csrc/sqlite_vfs.c instead), no extension loading (no
# dlopen), every connection exclusive (WAL's index in heap memory: the VFS has no shared memory),
# temporary files on the card (VACUUM's copy), not in RAM.
SQLITE_VITA_FLAGS="-DSQLITE_OS_OTHER=1 -USQLITE_ENABLE_LOAD_EXTENSION -DSQLITE_OMIT_LOAD_EXTENSION=1 -DSQLITE_DEFAULT_LOCKING_MODE=1 -DSQLITE_TEMP_STORE=1"

mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd)
export RUSTUP_HOME=$WORK/rustup CARGO_HOME=$WORK/cargo PATH=$WORK/cargo/bin:$PATH
export PROTOC_BINARY=$WORK/protoc/bin/protoc CARGO_BUILD_JOBS=$JOBS
ANKI=$WORK/anki
log() { echo "rslib_vita: $*" >&2; }

step_setup() {
    if [ ! -x "$WORK/cargo/bin/rustup" ]; then
        curl -sSfL -o "$WORK/rustup-init" \
            "https://static.rust-lang.org/rustup/archive/$RUSTUP_VERSION/x86_64-unknown-linux-gnu/rustup-init"
        echo "$RUSTUP_SHA256  $WORK/rustup-init" | sha256sum -c -
        chmod +x "$WORK/rustup-init"
        "$WORK/rustup-init" -y --no-modify-path --profile minimal --default-toolchain "$VITA_TOOLCHAIN" -c rust-src < /dev/null
    fi
    rustup toolchain install "$HOST_TOOLCHAIN" --profile minimal < /dev/null
    rustup toolchain install "$VITA_TOOLCHAIN" --profile minimal -c rust-src < /dev/null
    if [ ! -x "$PROTOC_BINARY" ]; then
        curl -sSfL -o "$WORK/protoc.zip" \
            https://github.com/protocolbuffers/protobuf/releases/download/v31.1/protoc-31.1-linux-x86_64.zip
        echo "$PROTOC_SHA256  $WORK/protoc.zip" | sha256sum -c -
        mkdir -p "$WORK/protoc"
        python3 -c 'import sys, zipfile; zipfile.ZipFile(sys.argv[1]).extractall(sys.argv[2])' "$WORK/protoc.zip" "$WORK/protoc"
        chmod +x "$PROTOC_BINARY"
    fi
    if [ ! -d "$ANKI/.git" ]; then
        git clone -q --depth 1 --branch "$ANKI_TAG" "$ANKI_GIT" "$ANKI"
        [ "$(git -C "$ANKI" rev-parse HEAD)" = "$ANKI_COMMIT" ] || { log "anki $ANKI_TAG is not $ANKI_COMMIT"; exit 1; }
        # English only: the translation submodules stay empty (rslib reads the English templates)
        mkdir -p "$ANKI/ftl/core-repo/core" "$ANKI/ftl/qt-repo/desktop"
        git -C "$ANKI" apply "$HERE/patches/anki-$ANKI_TAG.patch"
        cp "$HERE/Cargo.lock" "$ANKI/Cargo.lock"
    fi
    ln -sfn "$HERE/bridge" "$ANKI/afv_bridge"
    # ring, patched, where the workspace's [patch.crates-io] looks for it (../vendor from anki/)
    if [ ! -f "$WORK/vendor/ring-0.17.14/.afv-patched" ]; then
        mkdir -p "$WORK/vendor" && rm -rf "$WORK/vendor/ring-0.17.14"
        curl -sSfL -o "$WORK/vendor/ring-0.17.14.crate" https://static.crates.io/crates/ring/ring-0.17.14.crate
        echo "$RING_SHA256  $WORK/vendor/ring-0.17.14.crate" | sha256sum -c -
        tar -xzf "$WORK/vendor/ring-0.17.14.crate" -C "$WORK/vendor"
        patch -s -d "$WORK/vendor/ring-0.17.14" -p1 < "$HERE/patches/ring-0.17.14.patch"
        touch "$WORK/vendor/ring-0.17.14/.afv-patched"
    fi
    (cd "$ANKI" && cargo +"$HOST_TOOLCHAIN" fetch --locked < /dev/null)
    rustc +"$HOST_TOOLCHAIN" -V && rustc +"$VITA_TOOLCHAIN" -V && "$PROTOC_BINARY" --version
}

host_driver() { # host_driver TARGET_DIR OUT_DIR
    mkdir -p "$2"
    cc -O2 -Wall -Wextra -I"$HERE/bridge/include" -o "$2/rsl_driver" "$HERE/driver/rsl_driver.c" \
        "$1/release/libafv_rslib.a" -lpthread -ldl -lm
    cc -O2 -Wall -shared -fPIC -o "$2/heapcount.so" "$HERE/driver/heapcount.c"
}

step_host() {
    (cd "$ANKI" && CARGO_TARGET_DIR=$WORK/target-host cargo +"$HOST_TOOLCHAIN" build -p afv_rslib --release \
        --features heap-stats -j"$JOBS" < /dev/null)
    host_driver "$WORK/target-host" "$WORK/host"
}

step_host_vfs() {
    (cd "$ANKI" && CARGO_TARGET_DIR=$WORK/target-host-vfs LIBSQLITE3_FLAGS=$SQLITE_VITA_FLAGS \
        cargo +"$HOST_TOOLCHAIN" build -p afv_rslib --release --features heap-stats,vfs -j"$JOBS" < /dev/null)
    host_driver "$WORK/target-host-vfs" "$WORK/host-vfs"
}

vita_env() {
    export PATH=$VITASDK/bin:$PATH
    export CC_armv7_sony_vita_newlibeabihf=arm-vita-eabi-gcc CXX_armv7_sony_vita_newlibeabihf=arm-vita-eabi-g++
    export AR_armv7_sony_vita_newlibeabihf=arm-vita-eabi-ar
    # vita-elf-create takes no GOT-relative relocations (R_ARM_BASE_PREL, R_ARM_GOT_BREL): the C
    # dependencies (SQLite, zstd, ring) are built without -fPIC, as the target's Rust code is
    export CFLAGS_armv7_sony_vita_newlibeabihf=-fno-pic CXXFLAGS_armv7_sony_vita_newlibeabihf=-fno-pic
    export LIBSQLITE3_FLAGS=$SQLITE_VITA_FLAGS
}

step_vita() {
    vita_env
    for p in vita-z vita-s; do
        (cd "$ANKI" && CARGO_TARGET_DIR=$WORK/target-vita cargo +"$VITA_TOOLCHAIN" build -p afv_rslib \
            --target "$VITA_TARGET" -Z build-std=std,panic_abort --profile "$p" -j"$JOBS" < /dev/null)
    done
}

step_vita_link() {
    vita_env
    for p in vita-z vita-s; do
        local out=$WORK/vita/$p lib=$WORK/target-vita/$VITA_TARGET/$p/libafv_rslib.a
        mkdir -p "$out"
        arm-vita-eabi-gcc -Os -Wall -ffunction-sections -fdata-sections -DRSL_DRIVER_NO_MAIN -I"$HERE/bridge/include" \
            -c "$HERE/driver/rsl_driver.c" -o "$out/rsl_driver.o"
        arm-vita-eabi-gcc -Os -Wall -c "$HERE/driver/vita_main.c" -o "$out/vita_main.o"
        arm-vita-eabi-gcc -Wl,-q -Wl,--gc-sections \
            -o "$out/rsl_driver.elf" "$out/vita_main.o" "$out/rsl_driver.o" "$lib" -lpthread -lm
        vita-elf-create "$out/rsl_driver.elf" "$out/rsl_driver.velf" > "$out/velf.log"
        vita-make-fself -c "$out/rsl_driver.velf" "$out/eboot.bin" > "$out/self.log"
        {
            echo "== $p: $lib ($(stat -c %s "$lib") B)"
            ls -l "$out/rsl_driver.elf" "$out/rsl_driver.velf" "$out/eboot.bin"
            arm-vita-eabi-size "$out/rsl_driver.elf"
            arm-vita-eabi-size -A "$out/rsl_driver.elf" | grep -E '^\.(text|rodata|data|bss|ARM)'
            arm-vita-eabi-readelf -lW "$out/rsl_driver.velf" | sed -n '/Program Headers/,/^$/p'
            python3 "$HERE/size_breakdown.py" --imports "$out/rsl_driver.elf"
            python3 "$HERE/size_breakdown.py" "$out/rsl_driver.elf" | head -30
        } | tee "$out/report.txt"
    done
}

step_test() {
    NAME=anki-sync-rust-corr INFRA=$INFRA bash "$HERE/tests/host_correctness.sh" "$WORK/host/rsl_driver" /tmp/rsl-corr-unix
    NAME=anki-sync-rust-corrvfs INFRA=$INFRA bash "$HERE/tests/host_correctness.sh" "$WORK/host-vfs/rsl_driver" /tmp/rsl-corr-vfs
}

step_ram() {
    INFRA=$INFRA bash "$HERE/tests/ram.sh" "$WORK/host-vfs/rsl_driver" "$WORK/host-vfs/heapcount.so" /tmp/rsl-ram
}

[ $# -gt 0 ] || { sed -n '2,36p' "$0" | sed 's/^# \{0,1\}//'; exit 2; }
for s in "$@"; do
    case $s in
        setup) step_setup ;;
        host) step_host ;;
        host-vfs) step_host_vfs ;;
        vita) step_vita ;;
        vita-link) step_vita_link ;;
        test) step_test ;;
        ram) step_ram ;;
        *) log "unknown step $s"; exit 2 ;;
    esac
done
