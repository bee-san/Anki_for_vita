#!/usr/bin/env bash
# The engine for the PS Vita, in ci/Dockerfile.engine-vita's image, with no network: the rslib
# bridge's Vita staticlib (engine/rslib/build.sh setup vita, profile vita-z), then vita/build.sh: the
# engine's C layer (src/core, src/index, src/vita: sceIo files, SceNet start) and vita/engine_smoke.c
# linked with it into a SELF (a normal application) with -Wall -Wextra -Werror, the bridge's Vita
# checks on it (the only network libraries imported are SceNet and SceNetCtl; no insecure-http; no
# build path) and the sizes. Nothing runs on a console here (and Vita3K is not evidence).
set -euo pipefail
export AFV_TOOLCHAIN=/opt/afv-toolchain AFV_PREFETCH=/opt/afv-prefetch JOBS=${JOBS:-5} PROFILES=vita-z
export VITASDK=${VITASDK:-/usr/local/vitasdk}
export PATH=$VITASDK/bin:$PATH
T=${TMPDIR:-/tmp}
export WORK=$T/rslib-vita
echo "== the bridge (Vita staticlib, vita-z)"
bash engine/rslib/build.sh setup vita
echo "== the engine for the Vita"
bash vita/build.sh "$WORK/target-vita/armv7-sony-vita-newlibeabihf/vita-z/libafv_rslib.a" "$T/engine-vita"
