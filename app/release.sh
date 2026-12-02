#!/usr/bin/env bash
# Builds a release of CAD Markup with Velopack: the app folder (deploy.sh) plus velopack.dll,
# packed into Setup.exe + full/delta packages + the release feed, optionally uploaded to
# GitHub Releases. GitHub Actions runs it on every merge to main (.github/workflows/release.yml).
#
#   bash app/release.sh <version> <channel> [--publish]
#     version  semver: 0.2.0-dev.42 (dev) or 0.2.0 (stable)
#     channel  dev | stable
#     --publish  upload to GitHub Releases (needs GITHUB_TOKEN); dev releases are pre-releases
#   NOTES=<file.md>  release notes (shown in the app's "What's new")
#   OUT=<dir>        where the packages go (default app/releases/<channel>)
#
# Needs: MSYS2 UCRT64 toolchain (see README), the .NET SDK and vpk:
#   dotnet tool install -g vpk --version $VELOPACK_VERSION
set -euo pipefail
cd "$(dirname "$0")"
VERSION="${1:?version, e.g. 0.2.0-dev.42}"
CHANNEL="${2:?channel: dev or stable}"
PUBLISH=0; [ "${3:-}" = "--publish" ] && PUBLISH=1
VELOPACK_VERSION=1.2.161   # keep in step with the vpk tool
REPO=https://github.com/6S1P/cad-markup
OUT="${OUT:-releases/$CHANNEL}"
VPK="${VPK:-vpk}"
command -v "$VPK" >/dev/null || VPK="$HOME/.dotnet/tools/vpk"
export PATH=/c/msys64/ucrt64/bin:$PATH

# 1. Build with the version and channel baked in.
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCADMARKUP_TESTS=OFF \
  -DCADMARKUP_BUILD_VERSION="$VERSION" -DCADMARKUP_CHANNEL="$CHANNEL" >/dev/null

# 2. Velopack's C library (the app loads it at runtime as velopack.dll).
VDIR=build/velopack-$VELOPACK_VERSION
if [ ! -f "$VDIR/velopack.dll" ]; then
  mkdir -p "$VDIR"
  curl -fsSL -o "$VDIR/libc.zip" "https://github.com/velopack/velopack/releases/download/$VELOPACK_VERSION/velopack_libc_$VELOPACK_VERSION.zip"
  unzip -q -o -j "$VDIR/libc.zip" lib/velopack_libc_win_x64_msvc.dll -d "$VDIR"
  mv "$VDIR/velopack_libc_win_x64_msvc.dll" "$VDIR/velopack.dll"
  rm "$VDIR/libc.zip"
fi
export VELOPACK_DLL="$PWD/$VDIR/velopack.dll"

# 3. The app folder with every DLL (and the no-MSYS2 start check).
#    DEPLOY_ARGS=--no-check skips the start check (CI runners have no GPU for the 3D view).
DIST=build/dist NO_INNO=1 bash deploy.sh ${DEPLOY_ARGS:-}
APPDIR="build/dist/CAD Markup"

# 4. The previous release on this channel, so the pack can make a delta (small download).
mkdir -p "$OUT"
PRE=(); [ "$CHANNEL" = dev ] && PRE=(--pre)
if [ -z "${NO_DOWNLOAD:-}" ]; then  # NO_DOWNLOAD=1: a local test, deltas from what is in $OUT
  "$VPK" download github --repoUrl "$REPO" --channel "$CHANNEL" -o "$OUT" ${GITHUB_TOKEN:+--token "$GITHUB_TOKEN"} "${PRE[@]}" \
    || echo "No earlier $CHANNEL release to make a delta from (first release?)"
fi

# 5. Pack: Setup.exe, CADMarkup-<v>-full.nupkg, -delta.nupkg, releases.<channel>.json.
NOTES_ARGS=(); [ -n "${NOTES:-}" ] && NOTES_ARGS=(--releaseNotes "$NOTES")
#    PACK_ID / PACK_TITLE / SHORTCUTS override the id, name and shortcuts (a local test install).
"$VPK" pack --packId "${PACK_ID:-CADMarkup}" --packVersion "$VERSION" --packDir "$APPDIR" --mainExe CADMarkup.exe \
  --packTitle "${PACK_TITLE:-CAD Markup}" --shortcuts "${SHORTCUTS-Desktop,StartMenuRoot}" --icon icon.ico \
  --channel "$CHANNEL" -o "$OUT" "${NOTES_ARGS[@]}"

# 6. Publish.
if [ "$PUBLISH" = 1 ]; then
  "$VPK" upload github --repoUrl "$REPO" --token "${GITHUB_TOKEN:?GITHUB_TOKEN for --publish}" --channel "$CHANNEL" -o "$OUT" \
    --publish "${PRE[@]}" --tag "v$VERSION" --releaseName "CAD Markup $VERSION" --targetCommitish "${GITHUB_SHA:-main}"
fi
echo "Release $VERSION ($CHANNEL): app/$OUT"
