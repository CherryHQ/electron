#!/usr/bin/env bash
# macOS host: build darwin dist zips (+ node headers) in ~/electron-build/mac.
# Usage: build-mac.sh <ref> <version> <archs> <out_sub>
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
REF=$1 VERSION=$2 ARCHS=${3:-arm64,x64} OUT_SUB=$4

BUILD_ROOT=${CHERRY_BUILD_ROOT:-$HOME/electron-build}
export PATH="$BUILD_ROOT/depot_tools:/opt/homebrew/bin:$PATH"
export GIT_CACHE_PATH="$BUILD_ROOT/git-cache"
export SCCACHE_DIR="$BUILD_ROOT/sccache"
export SCCACHE_CACHE_SIZE=${SCCACHE_CACHE_SIZE:-150G}
unset HTTP_PROXY HTTPS_PROXY http_proxy https_proxy
if "$HERE/proxy-reachable.sh"; then
  echo "[cherry-ci] using proxy $CHERRY_HOST_PROXY"
  export HTTP_PROXY=$CHERRY_HOST_PROXY HTTPS_PROXY=$CHERRY_HOST_PROXY
  export NO_PROXY=localhost,127.0.0.1,192.168.5.0/24,10.211.55.0/24
else
  echo "[cherry-ci] proxy ${CHERRY_HOST_PROXY:-<unset>} unreachable, connecting directly"
fi

exec "$HERE/build-tree.sh" "$BUILD_ROOT/mac" mac "$REF" "$VERSION" "$ARCHS" \
  "$BUILD_ROOT/artifacts/$OUT_SUB" "${CHERRY_MAC_JOBS:-32}"
