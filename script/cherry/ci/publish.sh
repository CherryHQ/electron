#!/usr/bin/env bash
# macOS host: checksum CI outputs and (optionally) publish a GitHub Release.
# Usage: publish.sh <out_sub> <version> <release_tag|''> <target_sha>
# Assets are named like upstream (electron-v<version>-<platform>-<arch>.zip +
# SHASUMS256.txt), so @electron/get can consume them with:
#   ELECTRON_MIRROR=https://github.com/CherryHQ/electron/releases/download/
#   ELECTRON_CUSTOM_DIR=<release_tag>
set -euo pipefail
OUT_SUB=$1 VERSION=$2 TAG=${3:-} SHA=$4
BUILD_ROOT=${CHERRY_BUILD_ROOT:-$HOME/electron-build}
DIR="$BUILD_ROOT/artifacts/$OUT_SUB"
REPO=${GITHUB_REPOSITORY:-CherryHQ/electron}
GH=/opt/homebrew/bin/gh
[ -x "$GH" ] || GH=gh

cd "$DIR"
shopt -s nullglob
assets=(electron-v"$VERSION"-*.zip node-v"$VERSION"-headers.tar.gz)
symbols=(electron-v"$VERSION"-*-symbols.zip)
if [ ${#assets[@]} -eq 0 ]; then
  echo "no assets found in $DIR" >&2
  exit 1
fi
shasum -a 256 "${assets[@]}" | sed 's/  / */' >SHASUMS256.txt
cat SHASUMS256.txt

if [ ${#symbols[@]} -gt 0 ]; then
  if [ -n "${SENTRY_AUTH_TOKEN:-}" ] && [ -n "${SENTRY_ORG:-}" ] && [ -n "${SENTRY_PROJECT:-}" ] && command -v sentry-cli >/dev/null 2>&1; then
    tmp_syms=$(mktemp -d)
    trap 'rm -rf "$tmp_syms"' EXIT
    for sym_zip in "${symbols[@]}"; do
      python3 - "$sym_zip" "$tmp_syms" <<'PY'
import sys, zipfile
with zipfile.ZipFile(sys.argv[1]) as zf:
    zf.extractall(sys.argv[2])
PY
    done
    echo "[cherry-ci] uploading native debug symbols to Sentry ($SENTRY_ORG/$SENTRY_PROJECT)"
    sentry-cli debug-files upload --org "$SENTRY_ORG" --project "$SENTRY_PROJECT" "$tmp_syms"
  else
    echo "[cherry-ci] symbols generated (${#symbols[@]} archive(s)); set SENTRY_AUTH_TOKEN/SENTRY_ORG/SENTRY_PROJECT with sentry-cli to upload to Sentry"
  fi
fi

if [ -z "$TAG" ]; then
  echo "[cherry-ci] no release tag given, skipping GitHub Release"
  exit 0
fi

notes=$(cat <<EOF
Cherry custom Electron build

- Electron version: \`$VERSION\`
- Source: $REPO@$SHA
- Workflow run: ${GITHUB_SERVER_URL:-https://github.com}/$REPO/actions/runs/${GITHUB_RUN_ID:-local}

Use with @electron/get / electron-builder:

\`\`\`sh
ELECTRON_MIRROR=https://github.com/$REPO/releases/download/
ELECTRON_CUSTOM_DIR=$TAG
\`\`\`

\`\`\`
$(cat SHASUMS256.txt)
\`\`\`
EOF
)

if "$GH" release view "$TAG" -R "$REPO" >/dev/null 2>&1; then
  "$GH" release edit "$TAG" -R "$REPO" --notes "$notes"
else
  "$GH" release create "$TAG" -R "$REPO" --target "$SHA" --title "$TAG" \
    --notes "$notes" --prerelease
fi
"$GH" release upload "$TAG" -R "$REPO" --clobber "${assets[@]}" SHASUMS256.txt
"$GH" release view "$TAG" -R "$REPO" --json url,assets --jq '.url, (.assets[] | "\(.name) \(.size)")'
