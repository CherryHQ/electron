#!/usr/bin/env bash
# Incrementally build Electron dist zips in a persistent gclient checkout.
# Runs natively on macOS and inside the persistent Linux build container.
#
# Usage: build-tree.sh <gclient_root> <mac|linux> <ref> <version> <archs> <out_dir> <jobs>
#   gclient_root  directory containing .gclient and src/
#   ref           CherryHQ/electron commit SHA (or branch/tag) to build
#   version       Electron version baked into the binary, e.g. 45.2.2
#   archs         comma-separated: x64,arm64
#   out_dir       where electron-v<version>-<platform>-<arch>.zip is written
set -euo pipefail

ROOT=$1 PLATFORM=$2 REF=$3 VERSION=$4 ARCHS=$5 OUT_DIR=$6 JOBS=$7
REPO_URL=${CHERRY_ELECTRON_REPO_URL:-https://github.com/CherryHQ/electron.git}

case "$PLATFORM" in
  mac) DIST_PLATFORM=darwin ;;
  linux) DIST_PLATFORM=linux ;;
  *) echo "unknown platform: $PLATFORM" >&2; exit 2 ;;
esac

log() { echo "::group::[cherry-ci] $*"; }
endlog() { echo "::endgroup::"; }

mkdir -p "$OUT_DIR"
git config --global --add safe.directory '*' >/dev/null 2>&1 || true

log "Checkout CherryHQ/electron $REF"
# gclient points origin at the local git-cache mirror, so always fetch from GitHub.
git -C "$ROOT/src/electron" fetch --no-tags "$REPO_URL" "$REF"
git -C "$ROOT/src/electron" checkout -f --detach FETCH_HEAD
git -C "$ROOT/src/electron" log -1 --oneline
endlog

log "gclient sync (reapplies electron + cherry patches)"
(cd "$ROOT" && gclient sync -f --with_branch_heads --with_tags)
endlog

if command -v sccache >/dev/null 2>&1; then
  sccache --start-server >/dev/null 2>&1 || true
  sccache --zero-stats >/dev/null 2>&1 || true
fi

cd "$ROOT/src"
first=1
IFS=',' read -ra arch_list <<<"$ARCHS"
for arch in "${arch_list[@]}"; do
  out="out/Release-$arch"
  log "gn gen $out"
  mkdir -p "$out"
  {
    echo 'import("//electron/build/args/cherry_release.gn")'
    echo "target_cpu = \"$arch\""
    echo "override_electron_version = \"$VERSION\""
    echo 'cc_wrapper = "sccache"'
    if [ "$PLATFORM" = mac ]; then
      echo "v8_snapshot_toolchain = \"//electron/build/toolchain/mac:clang_${arch}_snapshot\""
    fi
    if [ "$PLATFORM" = linux ] && [ "$arch" = arm64 ]; then
      echo 'fatal_linker_warnings = false'
      echo 'enable_linux_installer = false'
    fi
  } >"$out/args.gn.new"
  # Only touch args.gn when it changes, so gn/ninja stay incremental.
  if ! cmp -s "$out/args.gn.new" "$out/args.gn"; then
    mv "$out/args.gn.new" "$out/args.gn"
  else
    rm "$out/args.gn.new"
  fi
  cat "$out/args.gn"
  gn gen "$out"
  endlog

  targets=(electron:electron_dist_zip)
  if [ "$PLATFORM" = mac ] && [ $first = 1 ]; then
    targets+=(electron:node_headers)
  fi

  log "ninja $out ${targets[*]}"
  # Compilers occasionally segfault under Rosetta/virtualization; ninja resumes
  # where it stopped, so retry a couple of times before giving up.
  for attempt in 1 2 3; do
    if ninja -C "$out" -j "$JOBS" "${targets[@]}"; then break; fi
    if [ $attempt = 3 ]; then echo "ninja failed 3 times" >&2; exit 1; fi
    echo "::warning::ninja $out failed (attempt $attempt), retrying"
  done
  endlog

  log "verify $out/dist.zip"
  python3 electron/script/zip_manifests/check-zip-manifest.py \
    "$out/dist.zip" "electron/script/zip_manifests/dist_zip.$PLATFORM.$arch.manifest"
  cp "$out/dist.zip" "$OUT_DIR/electron-v$VERSION-$DIST_PLATFORM-$arch.zip"
  if [ "$PLATFORM" = mac ] && [ $first = 1 ]; then
    cp "$out/gen/node_headers.tar.gz" "$OUT_DIR/node-v$VERSION-headers.tar.gz"
  fi
  endlog
  first=0
done

if command -v sccache >/dev/null 2>&1; then
  sccache --show-stats || true
fi
ls -l "$OUT_DIR"
echo "CHERRY_BUILD_OK $PLATFORM $ARCHS"
