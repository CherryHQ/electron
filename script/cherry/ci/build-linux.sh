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

# /artifacts in the container is $CHERRY_BUILD_ROOT/artifacts on the host.
docker --context "$CTX" exec "$CONTAINER" bash -lc "umask 0022 && chmod +x /work/bin/cherry-build-tree.sh && \
  /work/bin/cherry-build-tree.sh /work linux '$REF' '$VERSION' '$ARCHS' '/artifacts/$OUT_SUB' '${CHERRY_LINUX_JOBS:-32}'"
