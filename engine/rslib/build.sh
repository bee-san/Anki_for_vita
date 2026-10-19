#!/usr/bin/env bash
# engine/rslib/build.sh: Anki's own engine (rslib, Anki 26.09.3) behind the small C ABI in
# bridge/include/afv_rslib.h, for the host and for the PS Vita (docs/engine-rslib.md). Reproduces
# every build and test from a fresh checkout of this repository.
#
#   WORK=/big/dir bash engine/rslib/build.sh STEP...
#
# Steps (each needs the ones before it once; all are idempotent):
#   setup      the toolchain (ci/install-toolchain.sh: rustup 1.28.2, Rust 1.97.1, nightly-2026-10-11
#              + rust-src, protoc 31.1, all checked by hash) unless AFV_TOOLCHAIN has it; Anki 26.09.3
#              (tag, commit 29bb700b checked) patched with patches/anki-26.09.3.patch (re-applied
#              when the patch changes), this bridge as a member of Anki's workspace with the
#              Cargo.lock in this directory, ring 0.17.14 (checksum from that lock) patched with
#              patches/ring-0.17.14.patch in the workspace's afv_vendor/; then every crate fetched
#              (--locked: each checked against the lock's checksum). English only: the translation
#              submodules stay empty, and the Qt desktop's templates are left out (EXTRA_FTL_ROOT).
#              Installs nothing outside WORK (and AFV_TOOLCHAIN).
#   host       the staticlib for x86_64 (release, the counting allocator on), the C test driver
#              (driver/rsl_driver.c) and heapcount.so, in WORK/host
#   host-vfs   the same with the Vita's SQLite VFS (SQLITE_OS_OTHER, bridge/csrc/sqlite_vfs.c),
#              in WORK/host-vfs
#   unit       the bridge's own Rust unit tests (cargo test --lib: the extra roots' host scope)
#   host-asan  the host-vfs build with the C code written here (the VFS, the driver) under ASan and
#              UBSan (AGENTS.md), in WORK/host-asan; test runs the suite with it when SUITES says
#   vita       the staticlib for armv7-sony-vita-newlibeabihf with each profile of PROFILES
#              (default "vita-z vita-s": opt-level z / s, lto fat, codegen-units 1, panic abort),
#              every build path remapped (--remap-path-prefix, -ffile-prefix-map) to /afv/...
#   vita-link  each linked with the C driver (driver/vita_main.c) into a Vita ELF, velf and SELF
#              (vita-elf-create, vita-make-fself -c: a normal application, as Anki for Vita is);
#              sizes, segments and import libraries in WORK/vita/<profile>/report.txt
#   check-vita the Vita checks on each profile's build (ci/check_vita.py): the only network
#              imports are SceNet and SceNetCtl; no insecure-http code or text; no build path
#   test       tests/host_correctness.sh against a fresh local sync server (tests/infra/server.sh),
#              with the host build, then the host-vfs one (SUITES, default "host host-vfs")
#   ram        tests/ram.sh (host memory for 1k/10k/50k-note collections, the host-vfs build)
#   lock       after a change of the bridge's dependencies: lets cargo update the lock for the
#              bridge alone (no other crate changes) and copies it back to engine/rslib/Cargo.lock
#   licences   engine/rslib/licences-vita.tsv: every crate the Vita build links, its licence and pin
#
# Environment: AFV_APP_VERSION (the app's version, in the client string servers see: "anki,26.09.3
# (anki-for-vita-<version>),<os>"; default 0.1.0), WORK (default <repo>/build/rslib), AFV_TOOLCHAIN (where ci/install-toolchain.sh put
# rustup, the proxies and protoc; default WORK), AFV_PREFETCH (where ci/prefetch.sh put Anki, ring
# and the crates: then nothing is downloaded and cargo runs offline, as in CI's jobs, which have no
# network), CARGO_HOME (the crate cache; default AFV_PREFETCH/cargo, else WORK/cargo),
# VITASDK (default /usr/local/vitasdk, as in vitasdk/vitasdk:2026.08), JOBS (default 5),
# ANKI_PYTHON (the pinned anki package's Python, for the tests; default /opt/venv-anki/bin/python).
# The test servers are local and disposable: nothing here talks to AnkiWeb.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
WORK=${WORK:-$ROOT/build/rslib}
JOBS=${JOBS:-5}
VITASDK=${VITASDK:-/usr/local/vitasdk}
PROFILES=${PROFILES:-"vita-z vita-s"}
SUITES=${SUITES:-"host host-vfs"}
SANITIZE=address,undefined
ANKI_TAG=26.09.3
ANKI_COMMIT=29bb700b951e3f0c0cb69b77c0180fc1fe33e6ba
ANKI_GIT=${ANKI_GIT:-https://github.com/ankitects/anki.git}
HOST_TOOLCHAIN=1.97.1
VITA_TOOLCHAIN=nightly-2026-10-11
# ring 0.17.14 as Anki 26.09.3's Cargo.lock pins it (its checksum there)
RING_SHA256=a4689e6c2294d81e88dc6261c768b63bc4fcdb852be6d1352498b114f61383b7
VITA_TARGET=armv7-sony-vita-newlibeabihf
# SQLite for the Vita: no Unix VFS (bridge/csrc/sqlite_vfs.c instead), no extension loading (no
# dlopen), every connection exclusive (WAL's index in heap memory: the VFS has no shared memory),
# temporary files on the card (VACUUM's copy), not in RAM.
SQLITE_VITA_FLAGS="-DSQLITE_OS_OTHER=1 -USQLITE_ENABLE_LOAD_EXTENSION -DSQLITE_OMIT_LOAD_EXTENSION=1 -DSQLITE_DEFAULT_LOCKING_MODE=1 -DSQLITE_TEMP_STORE=1"

mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd)
TOOLCHAIN=${AFV_TOOLCHAIN:-$WORK}
PREFETCH=${AFV_PREFETCH:-}
if [ -n "$PREFETCH" ]; then
    export CARGO_HOME=${CARGO_HOME:-$PREFETCH/cargo} CARGO_NET_OFFLINE=true
fi
export RUSTUP_HOME=$TOOLCHAIN/rustup CARGO_HOME=${CARGO_HOME:-$WORK/cargo}
export PATH=$TOOLCHAIN/cargo/bin:$PATH PROTOC_BINARY=$TOOLCHAIN/protoc/bin/protoc
export CARGO_BUILD_JOBS=$JOBS RUSTUP_AUTO_INSTALL=0 CARGO_NET_RETRY=5
# The client string a sync server sees: rslib's "anki,<version> (<buildhash>),<os>" (and, in the
# sync header, "<version>,<buildhash>,<os>"), its buildhash read at compile time from
# <anki>/out/buildhash (rslib/build.rs; Anki's own build writes its git hash there, and without it
# the field is empty). setup writes "anki-for-vita-<AFV_APP_VERSION>": the app, never desktop
# Anki. AFV_APP_VERSION is the app's version, a build input (default 0.1.0); no spaces, so that a
# server's version parser still reads rslib's version first.
AFV_APP_VERSION=${AFV_APP_VERSION:-0.1.0}
case "$AFV_APP_VERSION" in
    "" | *[!A-Za-z0-9.+-]*) echo "build.sh: AFV_APP_VERSION must be letters, digits, '.', '+' or '-'" >&2; exit 2 ;;
esac
AFV_BUILDHASH="anki-for-vita-$AFV_APP_VERSION"
ANKI=$WORK/anki
RING=$ANKI/afv_vendor/ring-0.17.14
# rslib's strings: Anki's English core templates only, without the Qt desktop's (an empty extra root,
# as AnkiDroid's build gives its own). Besides dropping text the bridge never shows, it makes the
# build reproducible: modules in both the core and the Qt templates (errors, preferences, profiles)
# are joined in HashMap order by Anki's i18n build (rslib/i18n/write_strings.rs), which differs
# from one build to the next (found by CI's rslib-vita two-build check).
export EXTRA_FTL_ROOT=$ANKI/ftl/afv-extra
FTL_POLICY="ftl: core templates only (EXTRA_FTL_ROOT empty)"
log() { echo "rslib: $*" >&2; }

step_setup() {
    if [ ! -x "$TOOLCHAIN/cargo/bin/rustup" ] || [ ! -x "$PROTOC_BINARY" ]; then
        [ -z "$PREFETCH" ] || { log "no toolchain in $TOOLCHAIN (AFV_PREFETCH: nothing is downloaded)"; exit 1; }
        bash "$HERE/ci/install-toolchain.sh" "$TOOLCHAIN"
    fi
    if [ ! -d "$ANKI/.git" ]; then
        if [ -n "$PREFETCH" ]; then
            cp -a "$PREFETCH/anki" "$ANKI"   # a copy is the caller's own (git refuses another user's tree)
        else
            git clone -q --depth 1 --branch "$ANKI_TAG" "$ANKI_GIT" "$ANKI"
        fi
    fi
    [ "$(git -C "$ANKI" rev-parse HEAD)" = "$ANKI_COMMIT" ] || { log "anki $ANKI_TAG is not $ANKI_COMMIT"; exit 1; }
    local want have
    want=$( { cat "$HERE/patches/anki-$ANKI_TAG.patch" "$HERE/Cargo.lock"; echo "$FTL_POLICY"; } | sha256sum | cut -c1-64)
    have=$(cat "$ANKI/.afv-patch" 2>/dev/null || true)
    if [ "$want" != "$have" ]; then
        # Anki's tracked files back to the tag, then the patch and the lock (the target dirs stay:
        # cargo rebuilds only what changed)
        git -C "$ANKI" checkout -q -f "$ANKI_COMMIT" -- .
        git -C "$ANKI" apply "$HERE/patches/anki-$ANKI_TAG.patch"
        cp "$HERE/Cargo.lock" "$ANKI/Cargo.lock"
        # the i18n build script reruns only when a template changes, not when EXTRA_FTL_ROOT does
        find "$ANKI/ftl/core" -name '*.ftl' -exec touch {} +
        echo "$want" > "$ANKI/.afv-patch"
    fi
    # the client string's buildhash (rslib/build.rs: rerun when the file changes)
    mkdir -p "$ANKI/out"
    if [ "$(cat "$ANKI/out/buildhash" 2>/dev/null)" != "$AFV_BUILDHASH" ]; then
        printf '%s' "$AFV_BUILDHASH" > "$ANKI/out/buildhash"
    fi
    # English only: the translation submodules stay empty (rslib reads the English templates)
    mkdir -p "$ANKI/ftl/core-repo/core" "$ANKI/ftl/qt-repo/desktop" "$EXTRA_FTL_ROOT"
    ln -sfn "$HERE/bridge" "$ANKI/afv_bridge"
    # ring, patched, where the workspace's [patch.crates-io] looks for it
    if [ ! -f "$RING/.afv-patched" ] || ! cmp -s "$HERE/patches/ring-0.17.14.patch" "$RING/.afv-patched"; then
        mkdir -p "$ANKI/afv_vendor" && rm -rf "$RING"
        if [ -n "$PREFETCH" ]; then
            cp "$PREFETCH/ring-0.17.14.crate" "$ANKI/afv_vendor/ring-0.17.14.crate"
        else
            curl -sSfL --retry 3 -o "$ANKI/afv_vendor/ring-0.17.14.crate" https://static.crates.io/crates/ring/ring-0.17.14.crate
        fi
        echo "$RING_SHA256  $ANKI/afv_vendor/ring-0.17.14.crate" | sha256sum -c -
        tar -xzf "$ANKI/afv_vendor/ring-0.17.14.crate" -C "$ANKI/afv_vendor"
        rm -f "$ANKI/afv_vendor/ring-0.17.14.crate"
        patch -s -d "$RING" -p1 < "$HERE/patches/ring-0.17.14.patch"
        cp "$HERE/patches/ring-0.17.14.patch" "$RING/.afv-patched"
    fi
    (cd "$ANKI" && cargo +"$HOST_TOOLCHAIN" fetch --locked < /dev/null)
    rustc +"$HOST_TOOLCHAIN" -V && rustc +"$VITA_TOOLCHAIN" -V && "$PROTOC_BINARY" --version
}

host_driver() { # host_driver TARGET_DIR OUT_DIR [CFLAGS...]
    mkdir -p "$2"
    local t=$1 o=$2
    shift 2
    cc -O2 -Wall -Wextra -Werror -std=c99 "$@" -I"$HERE/bridge/include" -o "$o/rsl_driver" "$HERE/driver/rsl_driver.c" \
        "$t/release/libafv_rslib.a" -lpthread -ldl -lm
    set -- "$t" "$o"
    cc -O2 -Wall -Wextra -Werror -std=c99 -shared -fPIC -o "$2/heapcount.so" "$HERE/driver/heapcount.c"
    cp "$1/release/libafv_rslib.a" "$HERE/bridge/include/afv_rslib.h" "$2/"
}

step_host() {
    (cd "$ANKI" && CARGO_TARGET_DIR=$WORK/target-host cargo +"$HOST_TOOLCHAIN" build --locked -p afv_rslib --release \
        --features heap-stats -j"$JOBS" < /dev/null)
    host_driver "$WORK/target-host" "$WORK/host"
}

step_host_asan() {
    (cd "$ANKI" && CARGO_TARGET_DIR=$WORK/target-host-asan LIBSQLITE3_FLAGS=$SQLITE_VITA_FLAGS AFV_SANITIZE=$SANITIZE \
        cargo +"$HOST_TOOLCHAIN" build --locked -p afv_rslib --release --features heap-stats,vfs -j"$JOBS" < /dev/null)
    host_driver "$WORK/target-host-asan" "$WORK/host-asan" -fsanitize=$SANITIZE -fno-omit-frame-pointer \
        -fno-sanitize-recover=all -g
    rm -f "$WORK/host-asan/heapcount.so"   # an LD_PRELOAD before ASan's runtime is refused: not used there
}

step_unit() {
    (cd "$ANKI" && CARGO_TARGET_DIR=$WORK/target-host cargo +"$HOST_TOOLCHAIN" test --locked -p afv_rslib --release \
        --features heap-stats --lib -j"$JOBS" < /dev/null)
}

step_host_vfs() {
    (cd "$ANKI" && CARGO_TARGET_DIR=$WORK/target-host-vfs LIBSQLITE3_FLAGS=$SQLITE_VITA_FLAGS \
        cargo +"$HOST_TOOLCHAIN" build --locked -p afv_rslib --release --features heap-stats,vfs -j"$JOBS" < /dev/null)
    host_driver "$WORK/target-host-vfs" "$WORK/host-vfs"
}

vita_env() {
    export PATH=$VITASDK/bin:$PATH
    export CC_armv7_sony_vita_newlibeabihf=arm-vita-eabi-gcc CXX_armv7_sony_vita_newlibeabihf=arm-vita-eabi-g++
    export AR_armv7_sony_vita_newlibeabihf=arm-vita-eabi-ar
    # Build paths never reach the binary: each prefix is mapped to a fixed name (for Rust:
    # panic locations and std's paths; for C: __FILE__ and any debug line), so a build does not
    # depend on where it ran. The more specific prefixes come last (the last match wins).
    local map=("$ROOT=/afv/src" "$WORK=/afv/work" "$CARGO_HOME=/afv/cargo" "$RUSTUP_HOME=/afv/rustup")
    local rf="" cf="" m
    for m in "${map[@]}"; do rf="$rf --remap-path-prefix=$m"; cf="$cf -ffile-prefix-map=$m"; done
    export RUSTFLAGS="${rf# }"
    # vita-elf-create takes no GOT-relative relocations (R_ARM_BASE_PREL, R_ARM_GOT_BREL): the C
    # dependencies (SQLite, zstd, ring) are built without -fPIC, as the target's Rust code is
    export CFLAGS_armv7_sony_vita_newlibeabihf="-fno-pic$cf" CXXFLAGS_armv7_sony_vita_newlibeabihf="-fno-pic$cf"
    export LIBSQLITE3_FLAGS=$SQLITE_VITA_FLAGS
}

step_vita() {
    vita_env
    local p
    for p in $PROFILES; do
        (cd "$ANKI" && CARGO_TARGET_DIR=$WORK/target-vita cargo +"$VITA_TOOLCHAIN" build --locked -p afv_rslib \
            --target "$VITA_TARGET" -Z build-std=std,panic_abort --profile "$p" -j"$JOBS" < /dev/null)
    done
}

step_vita_link() {
    vita_env
    local p
    for p in $PROFILES; do
        local out=$WORK/vita/$p lib=$WORK/target-vita/$VITA_TARGET/$p/libafv_rslib.a
        mkdir -p "$out"
        cp "$lib" "$out/libafv_rslib.a"
        (cd "$HERE" && arm-vita-eabi-gcc -Os -Wall -Wextra -Werror -std=c99 -ffunction-sections -fdata-sections \
            -DRSL_DRIVER_NO_MAIN -Ibridge/include -c driver/rsl_driver.c -o "$out/rsl_driver.o" &&
            arm-vita-eabi-gcc -Os -Wall -Wextra -Werror -std=c99 -c driver/vita_main.c -o "$out/vita_main.o")
        arm-vita-eabi-gcc -Wl,-q -Wl,--gc-sections \
            -o "$out/rsl_driver.elf" "$out/vita_main.o" "$out/rsl_driver.o" "$out/libafv_rslib.a" -lpthread -lm
        vita-elf-create "$out/rsl_driver.elf" "$out/rsl_driver.velf" > "$out/velf.log"
        vita-make-fself -c "$out/rsl_driver.velf" "$out/eboot.bin" > "$out/self.log"
        {
            echo "== $p: libafv_rslib.a ($(stat -c %s "$lib") B)"
            ls -l "$out/rsl_driver.elf" "$out/rsl_driver.velf" "$out/eboot.bin"
            sha256sum "$out/libafv_rslib.a" "$out/rsl_driver.elf" "$out/eboot.bin"
            arm-vita-eabi-size "$out/rsl_driver.elf"
            arm-vita-eabi-size -A "$out/rsl_driver.elf" | grep -E '^\.(text|rodata|data|bss|ARM)'
            arm-vita-eabi-readelf -lW "$out/rsl_driver.velf" | sed -n '/Program Headers/,/^$/p'
            python3 "$HERE/size_breakdown.py" --imports "$out/rsl_driver.elf"
            python3 "$HERE/size_breakdown.py" "$out/rsl_driver.elf" | head -30
        } | tee "$out/report.txt"
    done
}

step_check_vita() {
    vita_env
    local p
    for p in $PROFILES; do
        python3 "$HERE/ci/check_vita.py" --elf "$WORK/vita/$p/rsl_driver.elf" --lib "$WORK/vita/$p/libafv_rslib.a" \
            --self "$WORK/vita/$p/eboot.bin" --forbid "$ROOT" --forbid "$WORK" --forbid "$CARGO_HOME" --forbid "$RUSTUP_HOME"
    done
    # the insecure-http feature (http:// endpoints, host tests only) does not even compile for the Vita
    p=${PROFILES%% *}
    if (cd "$ANKI" && CARGO_TARGET_DIR=$WORK/target-vita cargo +"$VITA_TOOLCHAIN" build --locked -p afv_rslib \
        --target "$VITA_TARGET" -Z build-std=std,panic_abort --profile "$p" --features insecure-http -j"$JOBS" \
        < /dev/null > "$WORK/vita/insecure-http.log" 2>&1); then
        echo "FAIL: the insecure-http feature built for the Vita"; exit 1
    fi
    if grep -q "for host test builds only" "$WORK/vita/insecure-http.log"; then
        echo "PASS: a Vita build with the insecure-http feature stops at the bridge's compile_error"
    else
        echo "FAIL: the insecure-http build failed for another reason ($WORK/vita/insecure-http.log)"; tail -20 "$WORK/vita/insecure-http.log"; exit 1
    fi
}

step_test() {
    local s
    for s in $SUITES; do
        bash "$HERE/tests/host_correctness.sh" "$WORK/$s/rsl_driver" "$WORK/suite-$s"
    done
}

step_ram() {
    bash "$HERE/tests/ram.sh" "$WORK/host-vfs/rsl_driver" "$WORK/host-vfs/heapcount.so" "$WORK/ram"
}

step_lock() {
    # a build without --locked: cargo adds or drops the bridge's own dependency edges and changes
    # no version (it never upgrades a locked crate on its own); the diff is printed for review
    (cd "$ANKI" && CARGO_TARGET_DIR=$WORK/target-host cargo +"$HOST_TOOLCHAIN" metadata --format-version 1 \
        < /dev/null > /dev/null)
    diff -u "$HERE/Cargo.lock" "$ANKI/Cargo.lock" || true
    cp "$ANKI/Cargo.lock" "$HERE/Cargo.lock"
    { cat "$HERE/patches/anki-$ANKI_TAG.patch" "$HERE/Cargo.lock"; echo "$FTL_POLICY"; } | sha256sum | cut -c1-64 > "$ANKI/.afv-patch"
}

step_licences() {
    (cd "$ANKI" && cargo +"$HOST_TOOLCHAIN" tree --locked --offline -p afv_rslib --target "$VITA_TARGET" \
        -e normal,no-proc-macro --prefix none --format '{p}|{l}' < /dev/null) |
        python3 "$HERE/ci/crate_licences.py" "$HERE/Cargo.lock" > "$HERE/licences-vita.tsv"
}

[ $# -gt 0 ] || { sed -n '2,47p' "$0" | sed 's/^# \{0,1\}//'; exit 2; }
for s in "$@"; do
    case $s in
        setup) step_setup ;;
        host) step_host ;;
        host-vfs) step_host_vfs ;;
        unit) step_unit ;;
        host-asan) step_host_asan ;;
        vita) step_vita ;;
        vita-link) step_vita_link ;;
        check-vita) step_check_vita ;;
        test) step_test ;;
        ram) step_ram ;;
        lock) step_lock ;;
        licences) step_licences ;;
        *) log "unknown step $s"; exit 2 ;;
    esac
done
