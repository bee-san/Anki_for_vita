#!/usr/bin/env bash
# CI job app-vita: the app's Vita build with no engine (vita/CMakeLists.txt, AFV_ENGINE=none): the
# eboot.bin of a normal application, its VPK (ANKV00001) with the LiveArea art, and its checks (the art
# and param.sfo: tools/check_app_assets.py; no network library: tools/check_app_imports.py); then the
# sizes and hashes of what it built. Runs with no network, in ci/Dockerfile.app-vita's image (VitaSDK
# 2026.08 by digest, with the pinned libvita2d in /opt/afv-vita-deps).
set -euo pipefail
cd "$(dirname "$0")/../.."
export VITASDK=${VITASDK:-/usr/local/vitasdk}
export PATH=$VITASDK/bin:$PATH
cmake -S vita -B build/vita -DCMAKE_BUILD_TYPE=Release -DAFV_VITA_DEPS=/opt/afv-vita-deps
cmake --build build/vita -j4
echo "== built"
for f in build/vita/eboot.bin build/vita/Anki_for_vita.vpk; do
  printf '%s  %s B  %s\n' "$(sha256sum "$f" | cut -c1-64)" "$(stat -c %s "$f")" "$(basename "$f")"
done
arm-vita-eabi-size build/vita/AnkiForVita
echo "== app-vita OK"
