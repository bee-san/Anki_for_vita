#!/usr/bin/env bash
# The duplicate index (src/index, docs/duplicate-index.md), in ci/Dockerfile.index's image: its C tests
# under AddressSanitizer and UndefinedBehaviorSanitizer (AGENTS.md), and the C builder's files, request
# parser and normalisation against the Python reference, tools/afv_index.py (tests/index), with
# collections that Anki 26.09.3 itself made (/opt/venv-anki; required: AFV_REQUIRE_ANKI=1).
set -euo pipefail
cd "$(dirname "$0")/../.."
export AFV_ANKI_PYTHON=/opt/venv-anki/bin/python AFV_REQUIRE_ANKI=1
cmake -S src/index -B build/index -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build/index -j 4
ctest --test-dir build/index --output-on-failure
