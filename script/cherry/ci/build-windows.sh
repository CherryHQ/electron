#!/usr/bin/env bash
# macOS host: build win32 dist zips inside the Parallels "Windows 11" VM.
# Usage: build-windows.sh <ref> <version> <archs> <out_sub>
# Resumes/starts the VM if needed; suspends it again afterwards when it was not
# running before and CHERRY_STOP_VMS=1.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
REF=$1 VERSION=$2 ARCHS=${3:-x64,arm64} OUT_SUB=$4

export PATH="/usr/local/bin:/opt/homebrew/bin:$PATH"
VM=${CHERRY_WIN_VM_NAME:-Windows 11}
BUILD_ROOT=${CHERRY_BUILD_ROOT:-$HOME/electron-build}

vm_state() { prlctl list -i "$VM" | awk '/^State:/{print $2}'; }

started=0
cleanup() {
  if [ "$started" = 1 ] && [ "${CHERRY_STOP_VMS:-1}" = 1 ]; then
    echo "[cherry-ci] suspending VM $VM"
    prlctl suspend "$VM" || true
  fi
}
trap cleanup EXIT INT TERM

state=$(vm_state)
if [ "$state" != running ]; then
  echo "[cherry-ci] VM $VM is $state, starting"
  started=1
  if [ "$state" = suspended ] || [ "$state" = paused ]; then
    prlctl resume "$VM"
  else
    prlctl start "$VM"
  fi
fi

echo "[cherry-ci] waiting for Parallels guest tools"
for _ in $(seq 1 90); do
  if prlctl exec "$VM" cmd /c "echo ready" >/dev/null 2>&1; then break; fi
  sleep 10
done
prlctl exec "$VM" cmd /c "echo ready"

# The guest sees these host folders as \\Mac\<name>.
prlctl set "$VM" --shf-host-set artifacts --path "$BUILD_ROOT/artifacts" --mode rw >/dev/null 2>&1 || true
mkdir -p "$BUILD_ROOT/win-scripts" "$BUILD_ROOT/artifacts/$OUT_SUB"
cp "$HERE/build-windows.ps1" "$BUILD_ROOT/win-scripts/cherry-ci-build.ps1"

out_win=${OUT_SUB//\//\\}
# The guest reaches the host proxy port via the Parallels gateway 10.211.55.2.
proxy_arg="-Proxy none"
if "$HERE/proxy-reachable.sh"; then
  port=${CHERRY_HOST_PROXY##*:}
  proxy_arg="-Proxy http://10.211.55.2:${port%%/*}"
fi
echo "[cherry-ci] guest proxy: $proxy_arg"
# Long PowerShell command lines hang the guest agent; always invoke a .ps1 file.
prlctl exec "$VM" cmd /c "powershell -NoProfile -InputFormat None -ExecutionPolicy Bypass -File \\\\Mac\\win-scripts\\cherry-ci-build.ps1 -Ref $REF -Version $VERSION -Archs $ARCHS -OutSub $out_win $proxy_arg -Jobs ${CHERRY_WIN_JOBS:-14} < NUL"

ls -l "$BUILD_ROOT/artifacts/$OUT_SUB"
