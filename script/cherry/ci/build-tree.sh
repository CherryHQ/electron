#!/usr/bin/env bash
# Incrementally build Electron dist zips in a persistent gclient checkout.
# Runs natively on macOS (mac + win cross-compile) and inside the persistent
# Linux build container.
#
# Usage: build-tree.sh <gclient_root> <mac|linux|win> <ref> <version> <archs> <out_dir> <jobs>
#   gclient_root  directory containing .gclient and src/
#   ref           CherryHQ/electron commit SHA (or branch/tag) to build
#   version       Electron version baked into the binary, e.g. 45.2.2
#   archs         comma-separated: x64,arm64
#   out_dir       where electron-v<version>-<platform>-<arch>.zip is written
set -euo pipefail

ROOT=$1 PLATFORM=$2 REF=$3 VERSION=$4 ARCHS=$5 OUT_DIR=$6 JOBS=$7
REPO_URL=${CHERRY_ELECTRON_REPO_URL:-https://github.com/CherryHQ/electron.git}

case "$PLATFORM" in
  mac)   DIST_PLATFORM=darwin; OUT_PREFIX=out/Release- ;;
  linux) DIST_PLATFORM=linux;  OUT_PREFIX=out/Release- ;;
  win)   DIST_PLATFORM=win32;  OUT_PREFIX=out/Release-win- ;;
  *) echo "unknown platform: $PLATFORM" >&2; exit 2 ;;
esac

log() { echo "::group::[cherry-ci] $*"; }
endlog() { echo "::endgroup::"; }

if command -v shasum >/dev/null 2>&1; then
  SHA256_CMD=(shasum -a 256)
else
  SHA256_CMD=(sha256sum)
fi

compute_sync_fingerprint() {
  (
    cd "$ROOT"
    "${SHA256_CMD[@]}" .gclient src/electron/DEPS src/electron/yarn.lock
    find src/electron/patches -type f | LC_ALL=C sort | xargs "${SHA256_CMD[@]}"
  ) | "${SHA256_CMD[@]}" | awk '{print $1}'
}

mkdir -p "$OUT_DIR"
git config --global --add safe.directory '*' >/dev/null 2>&1 || true

log "Checkout CherryHQ/electron $REF"
# gclient points origin at the local git-cache mirror, so always fetch from GitHub.
git -C "$ROOT/src/electron" fetch --no-tags "$REPO_URL" "$REF"
git -C "$ROOT/src/electron" checkout -f --detach FETCH_HEAD
git -C "$ROOT/src/electron" log -1 --oneline
endlog

fp_file="$ROOT/.cherry-sync-fingerprint"
new_fp=$(compute_sync_fingerprint)
old_fp=$(cat "$fp_file" 2>/dev/null || true)

need_sync=0
if [ "${CHERRY_FORCE_SYNC:-0}" = 1 ]; then
  need_sync=1
elif [ "$new_fp" != "$old_fp" ]; then
  need_sync=1
elif [ ! -f "$ROOT/src/build/util/LASTCHANGE" ]; then
  need_sync=1
elif [ "$PLATFORM" = win ] && [ ! -f "$ROOT/src/build/win_toolchain.json" ]; then
  need_sync=1
fi

if [ "$need_sync" = 1 ]; then
  log "gclient sync (reapplies electron + cherry patches)"
  (cd "$ROOT" && gclient sync -f --with_branch_heads --with_tags)
  printf '%s\n' "$new_fp" >"$fp_file"
  endlog
else
  echo "[cherry-ci] DEPS/patches unchanged ($new_fp); skipping gclient sync -f"
fi

if command -v sccache >/dev/null 2>&1; then
  want_gb=${SCCACHE_CACHE_SIZE:-150G}
  want_gb=${want_gb%[Gg]}
  sccache --start-server >/dev/null 2>&1 || true
  if ! sccache --show-stats 2>/dev/null | grep -qE "Max cache size[[:space:]]+${want_gb} GiB"; then
    echo "[cherry-ci] restarting sccache server to enforce ${want_gb} GiB max cache size"
    sccache --stop-server >/dev/null 2>&1 || true
    sccache --start-server >/dev/null 2>&1 || true
  fi
  sccache --zero-stats >/dev/null 2>&1 || true
fi

BUILD_SYMBOLS=${CHERRY_BUILD_SYMBOLS:-0}

cd "$ROOT/src"
first=1
IFS=',' read -ra arch_list <<<"$ARCHS"
for arch in "${arch_list[@]}"; do
  out="${OUT_PREFIX}${arch}"
  mkdir -p "$out"
  {
    echo 'import("//electron/build/args/cherry_release.gn")'
    if [ "$PLATFORM" = win ]; then
      echo 'target_os = "win"'
    fi
    echo "target_cpu = \"$arch\""
    echo "override_electron_version = \"$VERSION\""
    echo 'cc_wrapper = "sccache"'
    if [ "$BUILD_SYMBOLS" = 1 ]; then
      echo 'symbol_level = 1'
      if [ "$PLATFORM" = mac ]; then
        echo 'enable_dsyms = true'
      fi
    else
      echo 'symbol_level = 0'
      if [ "$PLATFORM" = mac ]; then
        echo 'enable_dsyms = false'
      fi
    fi
    if [ "$PLATFORM" = mac ]; then
      echo "v8_snapshot_toolchain = \"//electron/build/toolchain/mac:clang_${arch}_snapshot\""
    fi
    if [ "$PLATFORM" = linux ] && [ "$arch" = arm64 ]; then
      echo 'fatal_linker_warnings = false'
      echo 'enable_linux_installer = false'
    fi
  } >"$out/args.gn.new"
  # Only run gn gen when args.gn changes or build.ninja is missing; Ninja handles BUILD.gn changes.
  need_gn=0
  if [ ! -f "$out/build.ninja" ]; then
    need_gn=1
  fi
  if ! cmp -s "$out/args.gn.new" "$out/args.gn"; then
    mv "$out/args.gn.new" "$out/args.gn"
    need_gn=1
  else
    rm "$out/args.gn.new"
  fi
  if [ "$need_gn" = 1 ]; then
    log "gn gen $out"
    cat "$out/args.gn"
    gn gen "$out"
    endlog
  else
    echo "[cherry-ci] args.gn unchanged for $out; skipping redundant gn gen"
  fi

  targets=(electron:electron_dist_zip)
  if [ "$PLATFORM" = mac ] && [ $first = 1 ]; then
    targets+=(electron:node_headers)
  fi
  if [ "$BUILD_SYMBOLS" = 1 ] && [ "$PLATFORM" != win ]; then
    targets+=(electron:electron_symbols)
  fi

  log "ninja $out ${targets[*]}"
  # Compilers occasionally segfault under Rosetta/virtualization; ninja resumes
  # where it stopped. Retry up to 10 times on Linux (3 elsewhere) when a crash
  # signal occurred or build progress was made, and fail fast on deterministic errors.
  max_attempts=${CHERRY_NINJA_MAX_ATTEMPTS:-$([ "$PLATFORM" = linux ] && echo 10 || echo 3)}
  for ((attempt = 1; attempt <= max_attempts; attempt++)); do
    before_done=$(wc -l <"$out/.ninja_log" 2>/dev/null || echo 0)
    ninja_log=$(mktemp)
    if ninja -C "$out" -j "$JOBS" "${targets[@]}" 2>&1 | tee "$ninja_log"; then
      rm -f "$ninja_log"
      break
    fi
    after_done=$(wc -l <"$out/.ninja_log" 2>/dev/null || echo 0)
    crashed=0
    if grep -qE 'Segmentation fault|Bus error|Illegal instruction|Killed|signal [0-9]+' "$ninja_log"; then
      crashed=1
    fi
    rm -f "$ninja_log"
    if [ "$attempt" -ge "$max_attempts" ]; then
      echo "ninja failed after $attempt attempts" >&2
      exit 1
    fi
    if [ "$crashed" = 0 ] && [ "$after_done" -le "$before_done" ]; then
      echo "ninja failed without crash signal or build progress; not retrying" >&2
      exit 1
    fi
    echo "::warning::ninja $out failed (attempt $attempt/$max_attempts, crashed=$crashed, progress=$((after_done - before_done))), retrying"
  done
  endlog

  log "verify $out/dist.zip"
  manifest="electron/script/zip_manifests/dist_zip.$PLATFORM.$arch.manifest"
  if [ "$PLATFORM" = win ] && [ "$(uname -s)" = Darwin -o "$(uname -s)" = Linux ]; then
    # Cross-OS Windows builds disable use_v8_context_snapshot in Chromium and ship
    # snapshot_blob.bin instead of v8_context_snapshot.bin.
    tmp_manifest=$(mktemp)
    grep -vx 'v8_context_snapshot\.bin' "$manifest" >"$tmp_manifest"
    python3 electron/script/zip_manifests/check-zip-manifest.py "$out/dist.zip" "$tmp_manifest"
    rm -f "$tmp_manifest"
  else
    python3 electron/script/zip_manifests/check-zip-manifest.py "$out/dist.zip" "$manifest"
  fi
  cp "$out/dist.zip" "$OUT_DIR/electron-v$VERSION-$DIST_PLATFORM-$arch.zip"
  if [ "$PLATFORM" = mac ] && [ $first = 1 ]; then
    cp "$out/gen/node_headers.tar.gz" "$OUT_DIR/node-v$VERSION-headers.tar.gz"
  fi
  if [ "$BUILD_SYMBOLS" = 1 ]; then
    symbols_zip="$OUT_DIR/electron-v$VERSION-$DIST_PLATFORM-$arch-symbols.zip"
    if [ -d "$out/breakpad_symbols" ] && [ -n "$(find "$out/breakpad_symbols" -maxdepth 4 -type f 2>/dev/null | head -n 1)" ]; then
      python3 - "$out/breakpad_symbols" "$symbols_zip" <<'PY'
import os, sys, zipfile
src, dst = sys.argv[1], sys.argv[2]
with zipfile.ZipFile(dst, "w", zipfile.ZIP_DEFLATED) as zf:
    for root, _, files in os.walk(src):
        for name in sorted(files):
            full = os.path.join(root, name)
            zf.write(full, os.path.relpath(full, src))
PY
    elif [ "$PLATFORM" = win ] && [ -f "$out/electron.exe.pdb" ]; then
      python3 - "$out/electron.exe.pdb" "$symbols_zip" <<'PY'
import sys, zipfile
with zipfile.ZipFile(sys.argv[2], "w", zipfile.ZIP_DEFLATED) as zf:
    zf.write(sys.argv[1], "electron.exe.pdb")
PY
    fi
  fi
  endlog
  first=0
done

if command -v sccache >/dev/null 2>&1; then
  sccache --show-stats || true
fi
ls -l "$OUT_DIR"
echo "CHERRY_BUILD_OK $PLATFORM $ARCHS"
