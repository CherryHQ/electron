#!/usr/bin/env bash
# macOS host: build linux dist zips inside the persistent Colima container.
# Usage: build-linux.sh <ref> <version> <archs> <out_sub>
# Starts the Colima profile if needed; stops it again afterwards when it was
# not running before and CHERRY_STOP_VMS=1.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
REF=$1 VERSION=$2 ARCHS=${3:-x64,arm64} OUT_SUB=$4

export PATH="/opt/homebrew/bin:/usr/local/bin:$PATH"
PROFILE=${CHERRY_COLIMA_PROFILE:-electron-linux}
CTX=colima-$PROFILE
CONTAINER=${CHERRY_LINUX_CONTAINER:-cherry-electron-linux}

started=0
cleanup() {
  if [ "$started" = 1 ] && [ "${CHERRY_STOP_VMS:-1}" = 1 ]; then
    echo "[cherry-ci] stopping Colima profile $PROFILE"
    colima stop -p "$PROFILE" || true
  fi
}
trap cleanup EXIT INT TERM

if ! colima status -p "$PROFILE" >/dev/null 2>&1; then
  echo "[cherry-ci] starting Colima profile $PROFILE"
  started=1
  colima start -p "$PROFILE"
fi
docker --context "$CTX" start "$CONTAINER" >/dev/null
docker --context "$CTX" cp "$HERE/build-tree.sh" "$CONTAINER:/work/bin/cherry-build-tree.sh"

# The container env points HTTP(S)_PROXY at the host proxy (192.168.5.2:6152);
# drop it when that proxy is down so git/curl connect directly.
proxy_env=""
if ! "$HERE/proxy-reachable.sh"; then
  echo "[cherry-ci] host proxy unreachable, building without proxy"
  proxy_env="unset HTTP_PROXY HTTPS_PROXY http_proxy https_proxy;"
fi

# /artifacts in the container is $CHERRY_BUILD_ROOT/artifacts on the host.
docker --context "$CTX" exec \
  -e CHERRY_FORCE_SYNC="${CHERRY_FORCE_SYNC:-0}" \
  -e CHERRY_BUILD_SYMBOLS="${CHERRY_BUILD_SYMBOLS:-0}" \
  -e SCCACHE_CACHE_SIZE="${SCCACHE_CACHE_SIZE:-150G}" \
  "$CONTAINER" bash -lc "$proxy_env umask 0022 && chmod +x /work/bin/cherry-build-tree.sh && \
  /work/bin/cherry-build-tree.sh /work linux '$REF' '$VERSION' '$ARCHS' '/artifacts/$OUT_SUB' \"\${CHERRY_LINUX_JOBS:-\$(nproc)}\""
