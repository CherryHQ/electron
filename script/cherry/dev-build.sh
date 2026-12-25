#!/usr/bin/env bash
# Fast local sync + incremental Ninja build for Cherry Electron Fork.
# Usage: script/cherry/dev-build.sh [--dev|--release] [--lib-only] [--no-sync] [--jobs N] [--target <gn_target>]
set -euo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
REPO_ROOT=$(cd "$HERE/../.." && pwd)
BUILD_ROOT=${CHERRY_BUILD_ROOT:-$HOME/electron-build}
SRC_DIR="$BUILD_ROOT/mac/src"
OUT_ELEC="$SRC_DIR/electron"

MODE=dev
SYNC=1
JOBS=32
TARGET=""

while [ $# -gt 0 ]; do
  case "$1" in
    --dev) MODE=dev; shift ;;
    --release) MODE=release; shift ;;
    --lib-only) TARGET="electron:electron_lib"; shift ;;
    --no-sync) SYNC=0; shift ;;
    --jobs) JOBS=$2; shift 2 ;;
    --target) TARGET=$2; shift 2 ;;
    -h|--help)
      echo "Usage: $0 [--dev|--release] [--lib-only] [--no-sync] [--jobs N] [--target <gn_target>]"
      exit 0
      ;;
    *) echo "Unknown argument: $1" >&2; exit 2 ;;
  esac
done

ARCH=$(uname -m)
if [ "$ARCH" = "arm64" ]; then CPU=arm64; else CPU=x64; fi
if [ -z "$TARGET" ]; then TARGET=electron; fi

if [ "$MODE" = dev ]; then
  OUT_DIR="$SRC_DIR/out/Dev-$CPU"
  ARGS_IMPORT='import("//electron/build/args/cherry_dev.gn")'
else
  OUT_DIR="$SRC_DIR/out/Release-$CPU"
  ARGS_IMPORT='import("//electron/build/args/cherry_release.gn")'
fi

export PATH="$BUILD_ROOT/depot_tools:/opt/homebrew/bin:$PATH"
export SCCACHE_DIR="${SCCACHE_DIR:-$BUILD_ROOT/sccache}"
export SCCACHE_CACHE_SIZE="${SCCACHE_CACHE_SIZE:-150G}"
mkdir -p "$SCCACHE_DIR"

if command -v sccache >/dev/null 2>&1; then
  sccache --start-server >/dev/null 2>&1 || true
fi

if [ "$SYNC" = 1 ]; then
  echo "[dev-build] syncing changed files (rsync --checksum) -> $OUT_ELEC"
  # Keep cherry GN args in sync first
  mkdir -p "$OUT_ELEC/build/args"
  rsync -a --checksum "$REPO_ROOT/build/args/cherry_"*.gn "$OUT_ELEC/build/args/" 2>/dev/null || true

  # Sync modified / untracked tracked paths (excluding .context, out, dist artifacts)
  sync_list=$(mktemp)
  trap 'rm -f "$sync_list"' EXIT
  (
    cd "$REPO_ROOT"
    base_ref=$(git merge-base HEAD origin/cherry 2>/dev/null || echo HEAD)
    git diff --name-only "$base_ref"
    git ls-files --others --exclude-standard
  ) | sort -u >"$sync_list"
  if [ -s "$sync_list" ]; then
    rsync -a --checksum --files-from="$sync_list" "$REPO_ROOT/" "$OUT_ELEC/"
  fi
fi

ELECTRON_VERSION=${CHERRY_ELECTRON_VERSION:-}
if [ -z "$ELECTRON_VERSION" ]; then
  ELECTRON_VERSION=$(git -C "$REPO_ROOT" describe --tags --abbrev=0 --match 'v[0-9]*' --exclude '*-cherry*' HEAD)
fi
ELECTRON_VERSION=${ELECTRON_VERSION#v}
if [ -z "$ELECTRON_VERSION" ]; then
  echo "[dev-build] could not resolve Electron version from CHERRY_ELECTRON_VERSION or git tags" >&2
  exit 1
fi

mkdir -p "$OUT_DIR"
{
  echo "$ARGS_IMPORT"
  echo "target_cpu = \"$CPU\""
  echo "override_electron_version = \"$ELECTRON_VERSION\""
  echo 'cc_wrapper = "sccache"'
  echo "v8_snapshot_toolchain = \"//electron/build/toolchain/mac:clang_${CPU}_snapshot\""
  if [ "$MODE" = release ]; then
    if [ "${CHERRY_BUILD_SYMBOLS:-0}" = 1 ]; then
      echo 'symbol_level = 1'
      echo 'enable_dsyms = true'
    else
      echo 'symbol_level = 0'
      echo 'enable_dsyms = false'
    fi
  fi
} >"$OUT_DIR/args.gn.new"

cd "$SRC_DIR"
need_gn=0
if [ ! -f "$OUT_DIR/build.ninja" ]; then
  need_gn=1
fi
if ! cmp -s "$OUT_DIR/args.gn.new" "$OUT_DIR/args.gn" 2>/dev/null; then
  mv "$OUT_DIR/args.gn.new" "$OUT_DIR/args.gn"
  need_gn=1
else
  rm -f "$OUT_DIR/args.gn.new"
fi

if [ "$need_gn" = 1 ]; then
  echo "[dev-build] running gn gen $OUT_DIR"
  gn gen "$OUT_DIR"
fi

t0=$(date +%s)
echo "[dev-build] ninja -C $OUT_DIR -j $JOBS $TARGET"
ninja -C "$OUT_DIR" -j "$JOBS" "$TARGET"
t1=$(date +%s)
echo "[dev-build] completed in $((t1 - t0))s"

if command -v sccache >/dev/null 2>&1; then
  sccache --show-stats | grep -E "Compile requests|Cache hits |Cache misses|Cache location" || true
fi
