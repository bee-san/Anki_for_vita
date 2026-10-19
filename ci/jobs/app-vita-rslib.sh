#!/usr/bin/env bash
# CI job app-vita-rslib: the app with its engine, for the PS Vita, as it is released. The rslib bridge's
# staticlib built as CI's engine-vita job builds it (engine/rslib/build.sh setup vita: armv7-sony-vita-
# newlibeabihf, profile vita-z), twice: with AFV_APP_VERSION <version> and <version>-test.1, the client
# string a sync server sees; then tools/make_release.sh: the app's Vita build with AFV_ENGINE=rslib in
# both flavours (the normal build; the owner's test build, AFV_FLAVOUR=test), each built twice and compared
# byte for byte (eboot.bin and the VPK: audit-afv-deep N7), each with its checks (the LiveArea art and
# param.sfo: tools/check_app_assets.py; the imports, SceNet and SceNetCtl only: tools/check_app_imports.py),
# the source archives the About pages offer, and SHA256SUMS. Runs in ci/Dockerfile.app-vita-rslib's image
# (engine-vita's: vitasdk 2026.08 by digest, the bridge's pinned toolchain and its prefetched downloads;
# libvita2d in /opt/afv-vita-deps), with no network.
set -euo pipefail
cd "$(dirname "$0")/../.."
export AFV_TOOLCHAIN=/opt/afv-toolchain AFV_PREFETCH=/opt/afv-prefetch JOBS=${JOBS:-5} PROFILES=vita-z
export VITASDK=${VITASDK:-/usr/local/vitasdk}
T=${TMPDIR:-/tmp}
VERSION=$(sed -n 's/^#define AFV_APP_VERSION "\(.*\)"$/\1/p' src/core/engine.h)
TAG=${AFV_TEST_TAG:-test.1}
# the bridge twice: its client string carries the app's version (engine/rslib/build.sh AFV_APP_VERSION)
for v in "$VERSION" "$VERSION-$TAG"; do
  export WORK=$T/rslib-vita-$v AFV_APP_VERSION=$v # (as engine-vita builds it: the build paths remapped)
  bash engine/rslib/build.sh setup vita
  lib=$WORK/target-vita/armv7-sony-vita-newlibeabihf/vita-z/libafv_rslib.a
  echo "== the bridge for $v: $(stat -c %s "$lib") B, sha256 $(sha256sum < "$lib" | cut -c1-64)"
done
unset AFV_APP_VERSION
export PATH=$VITASDK/bin:$PATH
# the release's files: both flavours (the normal build and the owner's test build), each built twice and
# compared byte for byte, their source archives and SHA256SUMS (tools/make_release.sh)
AFV_VITA_DEPS=/opt/afv-vita-deps AFV_TEST_TAG=$TAG bash tools/make_release.sh \
  "$T/rslib-vita-$VERSION/target-vita/armv7-sony-vita-newlibeabihf/vita-z/libafv_rslib.a" \
  "$T/rslib-vita-$VERSION-$TAG/target-vita/armv7-sony-vita-newlibeabihf/vita-z/libafv_rslib.a" "$T/release"
echo "== app-vita-rslib OK"
