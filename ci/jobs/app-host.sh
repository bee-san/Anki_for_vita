#!/usr/bin/env bash
# CI job app-host: the app's screens on the host (host/tests/CMakeLists.txt: src/app with the scripted
# SDK and the fake engine), every suite under ASan and UBSan, and the tools' tests (the LiveArea art,
# its check, the pinned packages' installer). Runs in ci/Dockerfile.app-host's image.
set -euo pipefail
cd "$(dirname "$0")/../.."
echo "== cmake $(cmake --version | head -1 | cut -d' ' -f3), $(${CC:-cc} --version | head -1)"
cmake -S host/tests -B build/app-host -G Ninja -DAFV_SANITIZE=ON
cmake --build build/app-host
ctest --test-dir build/app-host --output-on-failure
# every suite runs with both sanitizers' runtimes linked in
for t in build/app-host/afv-*-tests; do
  syms=$(nm "$t") # (whole: grep -q would end nm early, and pipefail would read that as a failure)
  grep -q ' __asan_init' <<< "$syms" && grep -q ' __ubsan_handle' <<< "$syms" ||
    { echo "app-host: $t has no ASan or UBSan" >&2; exit 1; }
done
echo "== ASan and UBSan in all $(ls build/app-host/afv-*-tests | wc -l) suites"
echo "== the tools' tests"
python3 -m unittest discover -s tools/tests -p 'test_*.py' -v
echo "== app-host OK"
