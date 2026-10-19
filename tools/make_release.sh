#!/usr/bin/env bash
# tools/make_release.sh LIB TEST_LIB OUT: the release's files, built from this tree with the rslib engine
# (LIB and TEST_LIB: the bridge's Vita staticlib, engine/rslib/build.sh setup vita, built with
# AFV_APP_VERSION <version> and <version>-<tag>: the client string a sync server sees carries it), into OUT:
#   Anki_for_vita-<version>.vpk              the normal build (AFV_FLAVOUR=release)
#   Anki_for_vita-<version>-<tag>.vpk        the owner's test build (AFV_FLAVOUR=test, AFV_TEST_TAG)
#   Anki_for_vita-<version>[-<tag>]-source.tar.gz  this tree, the source each About page offers (AGPL-3.0)
#   SHA256SUMS
# Each VPK is built twice, in two directories, and must come out byte for byte the same (audit-afv-deep N7:
# tools/repro_vpk.py). Times come from SOURCE_DATE_EPOCH (the commit's time), else 1980-01-01.
# Needs VitaSDK (vitasdk/vitasdk:2026.08) on PATH and libvita2d in AFV_VITA_DEPS (/opt/afv-vita-deps).
set -euo pipefail
LIB=${1:?usage: tools/make_release.sh LIB TEST_LIB OUT}
TEST_LIB=${2:?usage: tools/make_release.sh LIB TEST_LIB OUT}
OUT=${3:?usage: tools/make_release.sh LIB TEST_LIB OUT}
cd "$(dirname "$0")/.."
DEPS=${AFV_VITA_DEPS:-/opt/afv-vita-deps}
TAG=${AFV_TEST_TAG:-test.1}
VERSION=$(sed -n 's/^#define AFV_APP_VERSION "\(.*\)"$/\1/p' src/core/engine.h)
[ -n "$VERSION" ] || { echo "make_release: no AFV_APP_VERSION in src/core/engine.h" >&2; exit 1; }
export SOURCE_DATE_EPOCH=${SOURCE_DATE_EPOCH:-315532800}
T=${TMPDIR:-/tmp}/afv-release
rm -rf "$T" && mkdir -p "$T" "$OUT"

build() { # flavour dir
  local lib=$LIB
  [ "$1" = test ] && lib=$TEST_LIB
  cmake -S vita -B "$2" -DCMAKE_BUILD_TYPE=Release -DAFV_VITA_DEPS="$DEPS" -DAFV_ENGINE=rslib \
    -DAFV_RSLIB_VITA_LIB="$lib" -DAFV_FLAVOUR="$1" -DAFV_TEST_TAG="$TAG" > "$2.cmake.log"
  cmake --build "$2" -j"${JOBS:-4}" > "$2.build.log" 2>&1 || { tail -30 "$2.build.log" >&2; return 1; }
  grep -h 'app imports' "$2.build.log"
}

for flavour in release test; do
  build "$flavour" "$T/$flavour-a"
  build "$flavour" "$T/$flavour-b"
  for f in eboot.bin Anki_for_vita.vpk; do
    if cmp -s "$T/$flavour-a/$f" "$T/$flavour-b/$f"; then
      echo "PASS: the $flavour $f is byte-identical in two builds ($(stat -c %s "$T/$flavour-a/$f") B)"
    else
      echo "FAIL: the $flavour $f differs between two builds" >&2; exit 1
    fi
  done
  name=Anki_for_vita-$VERSION; [ "$flavour" = test ] && name=$name-$TAG
  cp "$T/$flavour-a/Anki_for_vita.vpk" "$OUT/$name.vpk"
  # the source the About page offers: this tree as it was built (no build output), in a fixed order and time
  tar --sort=name --mtime="@$SOURCE_DATE_EPOCH" --owner=0 --group=0 --numeric-owner --exclude=./build \
    --exclude=./.git --transform "s,^\.,$name," -cf - . | gzip -9n > "$OUT/$name-source.tar.gz"
  echo "== $flavour: $(arm-vita-eabi-size "$T/$flavour-a/AnkiForVita" | tail -1)"
done
(cd "$OUT" && sha256sum Anki_for_vita-*.vpk Anki_for_vita-*-source.tar.gz > SHA256SUMS && cat SHA256SUMS)
ls -l "$OUT"
