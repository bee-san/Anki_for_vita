#!/usr/bin/env bash
# CI job app-vita-rslib: the app with its engine, for the PS Vita. The rslib bridge's staticlib built
# as CI's rslib-vita job builds it (engine/rslib/build.sh setup vita: armv7-sony-vita-newlibeabihf,
# profile vita-z), then the app's Vita build with AFV_ENGINE=rslib (vita/CMakeLists.txt: feat/engine's
# C layer, src/vita/vita_fs.c and src/vita/net.c over it), its VPK and its checks: the LiveArea art and
# param.sfo (tools/check_app_assets.py) and the imports, SceNet and SceNetCtl only
# (tools/check_app_imports.py). Then the sizes and hashes. Runs in ci/Dockerfile.app-vita-rslib's image
# (engine-vita's: vitasdk 2026.08 by digest, the bridge's pinned toolchain and its prefetched downloads;
# libvita2d in /opt/afv-vita-deps), with no network.
set -euo pipefail
cd "$(dirname "$0")/../.."
export AFV_TOOLCHAIN=/opt/afv-toolchain AFV_PREFETCH=/opt/afv-prefetch JOBS=${JOBS:-5} PROFILES=vita-z
export VITASDK=${VITASDK:-/usr/local/vitasdk}
T=${TMPDIR:-/tmp}
export WORK=$T/rslib-vita # (as engine-vita builds it: the same bytes, the build paths remapped)
bash engine/rslib/build.sh setup vita
lib=$WORK/target-vita/armv7-sony-vita-newlibeabihf/vita-z/libafv_rslib.a
echo "== the bridge: $(stat -c %s "$lib") B, sha256 $(sha256sum < "$lib" | cut -c1-64)"
export PATH=$VITASDK/bin:$PATH
cmake -S vita -B build/vita-rslib -DCMAKE_BUILD_TYPE=Release -DAFV_VITA_DEPS=/opt/afv-vita-deps \
  -DAFV_ENGINE=rslib -DAFV_RSLIB_VITA_LIB="$lib"
cmake --build build/vita-rslib -j4
echo "== built"
for f in build/vita-rslib/eboot.bin build/vita-rslib/Anki_for_vita.vpk; do
  printf '%s  %s B  %s\n' "$(sha256sum "$f" | cut -c1-64)" "$(stat -c %s "$f")" "$(basename "$f")"
done
arm-vita-eabi-size build/vita-rslib/AnkiForVita
echo "== app-vita-rslib OK"
