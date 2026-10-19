#!/usr/bin/env bash
# ci/jobs/index.sh: the duplicate index (src/index, docs/duplicate-index.md) in ci/Dockerfile.index's
# image: its C tests under AddressSanitizer and UndefinedBehaviorSanitizer (AGENTS.md), and the C
# builder's files, request parser and normalisation against the Python reference, tools/afv_index.py
# (tests/index), with Anki 26.9.3's own collections when /opt/venv-anki has the anki package.
set -euo pipefail
cd "$(dirname "$0")/../.."
cmake -S src/index -B build/index -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build/index -j 4
if [ -x /opt/venv-anki/bin/python ]; then
  export AFV_ANKI_PYTHON=/opt/venv-anki/bin/python AFV_REQUIRE_ANKI=1
fi
ctest --test-dir build/index --output-on-failure
