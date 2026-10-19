#!/usr/bin/env bash
# The engine's C layer on the host (src/core over the rslib bridge, docs/engine.md), in
# ci/Dockerfile.engine-host's image, with no network:
# - the bridge's host staticlib (engine/rslib/build.sh setup host: Anki 26.09.3 patched, the crates
#   of the pinned Cargo.lock, all from the image's prefetch);
# - the C layer, the host CLI afv-sync and the unit tests, with -Wall -Wextra -Werror, under ASan and
#   UBSan (gcc), and the unit tests run: names, JSON limits, the .old rule on a file system whose
#   rename refuses an existing name, the inbox and outbox over a fake store;
# - tests/engine/test_engine.py: the engine at its interfaces through afv-sync against tests/infra's
#   local official sync server (TLS front, test CA) with refclient.py as the desktop: two clients'
#   inboxes, every rejection, the desktop's dump, a full download re-adding, a sync cut at every
#   request, SIGKILLs, the duplicate index against tools/afv_index.py, no secret in any report.
# Never AnkiWeb.
set -euo pipefail
export AFV_TOOLCHAIN=/opt/afv-toolchain AFV_PREFETCH=/opt/afv-prefetch JOBS=${JOBS:-5}
T=${TMPDIR:-/tmp}
export WORK=$T/rslib-host
echo "== the bridge (host staticlib)"
bash engine/rslib/build.sh setup host
LIB=$WORK/target-host/release/libafv_rslib.a
echo "== the C layer under ASan and UBSan"
cmake -S . -B "$T/engine-host" -G Ninja -DCMAKE_C_COMPILER=gcc -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DAFV_SANITIZE=ON -DAFV_RSLIB_LIB="$LIB" -DCMAKE_C_FLAGS=-Werror
cmake --build "$T/engine-host"
echo "== unit tests"
ASAN_OPTIONS=detect_leaks=1 "$T/engine-host/afv-unit-tests"
echo "== interface tests"
AFV_SYNC="$T/engine-host/afv-sync" ASAN_OPTIONS=detect_leaks=1 python3 tests/engine/test_engine.py
