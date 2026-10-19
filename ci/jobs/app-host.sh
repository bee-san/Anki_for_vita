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
echo "== the tools' tests"
python3 -m unittest discover -s tools/tests -p 'test_*.py' -v
echo "== app-host OK"
