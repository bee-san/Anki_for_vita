#!/usr/bin/env bash
# vita/build.sh LIB OUT: the engine's C layer (src/core, src/index, src/vita) and vita/engine_smoke.c
# for the PS Vita, linked with the rslib bridge's Vita staticlib LIB into OUT/engine_smoke.elf, .velf
# and eboot.bin (vita-make-fself -c: a normal application), with -Wall -Wextra -Werror; then the
# bridge's Vita checks on the ELF (engine/rslib/ci/check_vita.py: the only network libraries imported
# are SceNet and SceNetCtl; no insecure-http marker; no build path) and the sizes. Needs VitaSDK
# (vitasdk/vitasdk:2026.08) on PATH.
set -euo pipefail
LIB=${1:?usage: vita/build.sh LIB OUT}
OUT=${2:?usage: vita/build.sh LIB OUT}
cd "$(dirname "$0")/.."
mkdir -p "$OUT"
CF=(-std=c99 -Os -Wall -Wextra -Wno-unused-parameter -Werror -ffunction-sections -fdata-sections
    -Isrc/core -Isrc/index -Isrc/vita -Iengine/rslib/bridge/include)
objs=()
for f in src/core/arena.c src/core/jstream.c src/core/fs.c src/core/names.c src/core/inbox.c src/core/roots.c src/core/account.c src/core/engine.c \
         src/core/store_rslib.c src/core/index_rslib.c src/index/afv_index.c src/index/afv_index_lookup.c \
         src/index/afv_sha256.c src/vita/vita_fs.c src/vita/vita_net.c vita/engine_smoke.c; do
  o=$OUT/$(basename "$f" .c).o
  arm-vita-eabi-gcc "${CF[@]}" -c "$f" -o "$o"
  objs+=("$o")
done
arm-vita-eabi-gcc -Wl,-q -Wl,--gc-sections -o "$OUT/engine_smoke.elf" "${objs[@]}" "$LIB" \
  -lSceNet_stub -lSceNetCtl_stub -lSceSysmodule_stub -lpthread -lm
vita-elf-create "$OUT/engine_smoke.elf" "$OUT/engine_smoke.velf" > /dev/null
vita-make-fself -c "$OUT/engine_smoke.velf" "$OUT/eboot.bin"
echo "== sizes (arm-vita-eabi-size; the C layer's objects, then the linked ELF)"
arm-vita-eabi-size "${objs[@]}" "$OUT/engine_smoke.elf"
echo "eboot.bin: $(stat -c %s "$OUT/eboot.bin") B"
echo "== the Vita checks"
python3 engine/rslib/ci/check_vita.py --elf "$OUT/engine_smoke.elf" --lib "$LIB" --self "$OUT/eboot.bin"
