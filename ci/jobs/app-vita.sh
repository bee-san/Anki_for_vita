#!/usr/bin/env bash
# CI job app-vita: the app's Vita build (vita/CMakeLists.txt): the pinned libvita2d package into a
# prefix of its own (tools/setup_vita_deps.py), the eboot.bin of a normal application, its VPK
# (ANKV00001) with the LiveArea art, and the VPK's check (tools/check_app_assets.py); then the sizes
# and hashes of what it built. Runs in ci/Dockerfile.app-vita's image (VitaSDK 2026.08, by digest).
set -euo pipefail
cd "$(dirname "$0")/../.."
export VITASDK=${VITASDK:-/usr/local/vitasdk}
export PATH=$VITASDK/bin:$PATH
python3 tools/setup_vita_deps.py --prefix build/vita-deps
cmake -S vita -B build/vita -DCMAKE_BUILD_TYPE=Release -DAFV_VITA_DEPS="$PWD/build/vita-deps"
cmake --build build/vita -j4
echo "== built"
for f in build/vita/eboot.bin build/vita/Anki_for_vita.vpk; do
  printf '%s  %s B  %s\n' "$(sha256sum "$f" | cut -c1-64)" "$(stat -c %s "$f")" "$(basename "$f")"
done
arm-vita-eabi-size build/vita/AnkiForVita
echo "== app-vita OK"
