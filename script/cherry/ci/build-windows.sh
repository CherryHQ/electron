#!/usr/bin/env bash
# macOS host: cross-compile win32 dist zips bare-metal in ~/electron-build/mac
# using the packaged VS/Windows SDK toolchain in ~/electron-build/win-toolchain.
# Usage: build-windows.sh <ref> <version> <archs> <out_sub>
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
REF=$1 VERSION=$2 ARCHS=${3:-x64,arm64} OUT_SUB=$4

BUILD_ROOT=${CHERRY_BUILD_ROOT:-$HOME/electron-build}
TOOLCHAIN_DIR=${CHERRY_WIN_TOOLCHAIN_DIR:-$BUILD_ROOT/win-toolchain}
export PATH="$BUILD_ROOT/depot_tools:/opt/homebrew/bin:$PATH"
export GIT_CACHE_PATH="$BUILD_ROOT/git-cache"
export SCCACHE_DIR="$BUILD_ROOT/sccache"
export SCCACHE_CACHE_SIZE=${SCCACHE_CACHE_SIZE:-150G}

if [ ! -f "$TOOLCHAIN_DIR/HASH" ]; then
  echo "missing packaged Windows toolchain HASH at $TOOLCHAIN_DIR/HASH" >&2
  exit 1
fi
expected_hash=$(sed -n "s/^TOOLCHAIN_HASH = '\([^']*\)'.*/\1/p" \
  "$BUILD_ROOT/mac/src/build/vs_toolchain.py" | head -n 1)
if [ -z "$expected_hash" ]; then
  echo "failed to read TOOLCHAIN_HASH from $BUILD_ROOT/mac/src/build/vs_toolchain.py" >&2
  exit 1
fi
pkg_hash=$(tr -d '[:space:]' <"$TOOLCHAIN_DIR/HASH")
export DEPOT_TOOLS_WIN_TOOLCHAIN=1
export DEPOT_TOOLS_WIN_TOOLCHAIN_BASE_URL="$TOOLCHAIN_DIR"
export "GYP_MSVS_HASH_${expected_hash}=${pkg_hash}"

unset HTTP_PROXY HTTPS_PROXY http_proxy https_proxy
if "$HERE/proxy-reachable.sh"; then
  echo "[cherry-ci] using proxy $CHERRY_HOST_PROXY"
  export HTTP_PROXY=$CHERRY_HOST_PROXY HTTPS_PROXY=$CHERRY_HOST_PROXY
  export NO_PROXY=localhost,127.0.0.1,192.168.5.0/24,10.211.55.0/24
else
  echo "[cherry-ci] proxy ${CHERRY_HOST_PROXY:-<unset>} unreachable, connecting directly"
fi

exec "$HERE/build-tree.sh" "$BUILD_ROOT/mac" win "$REF" "$VERSION" "$ARCHS" \
  "$BUILD_ROOT/artifacts/$OUT_SUB" "${CHERRY_WIN_JOBS:-32}"
