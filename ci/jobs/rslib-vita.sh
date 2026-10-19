#!/usr/bin/env bash
# The rslib bridge for the PS Vita (engine/rslib, docs/engine-rslib.md), in ci/Dockerfile.rslib-vita's
# image: the staticlib for armv7-sony-vita-newlibeabihf (profile vita-z: opt-level z, fat LTO, panic
# abort; -Z build-std), linked with the C test driver into a Vita ELF and SELF (a normal application),
# then the Vita checks (engine/rslib/ci/check_vita.py):
# - the only network libraries it imports are SceNet and SceNetCtl;
# - no insecure-http code or text: the feature does not compile for the Vita, and its marker is absent;
# - no build path in it (all remapped); and two clean builds, in two directories, give the same bytes.
set -euo pipefail
# No network: the image has the toolchain and every download (AFV_PREFETCH, engine/rslib/ci/prefetch.sh).
export AFV_TOOLCHAIN=/opt/afv-toolchain AFV_PREFETCH=/opt/afv-prefetch JOBS=${JOBS:-5} PROFILES=vita-z
export VITASDK=${VITASDK:-/usr/local/vitasdk}
T=${TMPDIR:-/tmp}
for b in a b; do
  rm -rf "$T/rslib-vita-$b"
  WORK=$T/rslib-vita-$b bash engine/rslib/build.sh setup vita vita-link check-vita
done
echo "== two clean builds"
for f in libafv_rslib.a rsl_driver.elf eboot.bin; do
  a=$(sha256sum < "$T/rslib-vita-a/vita/vita-z/$f" | cut -c1-64)
  b=$(sha256sum < "$T/rslib-vita-b/vita/vita-z/$f" | cut -c1-64)
  if [ "$a" = "$b" ]; then echo "PASS: $f byte-identical in $T/rslib-vita-a and $T/rslib-vita-b ($(stat -c %s "$T/rslib-vita-a/vita/vita-z/$f") B, sha256 $a)"
  else echo "FAIL: $f differs: $a $b"; exit 1; fi
done
