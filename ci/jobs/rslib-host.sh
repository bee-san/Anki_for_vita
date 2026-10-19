#!/usr/bin/env bash
# The rslib bridge on the host (engine/rslib, docs/engine-rslib.md), in ci/Dockerfile.rslib-host's image:
# Anki 26.09.3 fetched and patched, every crate fetched against the pinned Cargo.lock's checksums, the
# bridge built twice (SQLite's Unix VFS, and the Vita's VFS on the host) with the C test driver
# (-Wall -Wextra -Werror), a third with the C code written here (the VFS, the driver) under ASan and
# UBSan, the bridge's Rust unit tests, then engine/rslib/tests/host_correctness.sh with each build:
# the driver as the device against tests/infra's local official sync server (TLS front, test CA),
# refclient.py as the desktop. Never AnkiWeb.
set -euo pipefail
# No network: the image has the toolchain and every download (AFV_PREFETCH, engine/rslib/ci/prefetch.sh);
# the suite talks only to the local server on the loopback interface.
export AFV_TOOLCHAIN=/opt/afv-toolchain AFV_PREFETCH=/opt/afv-prefetch JOBS=${JOBS:-5}
export WORK=${TMPDIR:-/tmp}/rslib-host
bash engine/rslib/build.sh setup host host-vfs host-asan unit
SUITES="host host-vfs host-asan" bash engine/rslib/build.sh test
