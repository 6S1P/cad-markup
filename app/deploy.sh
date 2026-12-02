#!/usr/bin/env bash
# Builds the app and collects it with every DLL it needs into app/dist/CAD Markup/, checks
# that the folder runs without MSYS2 on PATH, then (if Inno Setup is installed) makes the
# installer app/dist/CADMarkup-Setup.exe.
# Run from Git Bash or the MSYS2 UCRT64 shell:  bash app/deploy.sh [--no-check]
# DIST=<folder> puts the output somewhere else than app/dist.
set -euo pipefail
cd "$(dirname "$0")"
UCRT=/c/msys64/ucrt64
export PATH="$UCRT/bin:$PATH"
CHECK=1; [ "${1:-}" = "--no-check" ] && CHECK=0

DIST="${DIST:-dist}"
OUT="$DIST/CAD Markup"
# A running copy of the app keeps its files locked: rm -rf would then delete half the
# folder and leave a broken app. Renaming the exe fails while it runs, so try that first.
if [ -f "$OUT/CADMarkup.exe" ]; then
  if ! mv "$OUT/CADMarkup.exe" "$OUT/CADMarkup.exe.old" 2>/dev/null; then
    echo "app/$OUT/CADMarkup.exe is running. Close CAD Markup and run this again." >&2
    exit 1
  fi
fi

cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release >/dev/null  # keeps version/channel set by release.sh
cmake --build build

rm -rf "$OUT" "$DIST/CADMarkup-Setup.exe"
mkdir -p "$OUT"
cp build/cadmarkup.exe "$OUT/CADMarkup.exe"
cp build/engine/cadengine.exe "$OUT/"  # tests STEP files in a separate process before import
cp icon.ico "$OUT/"
# Velopack's updater library (release.sh fetches it); without it the app has no updates.
[ -n "${VELOPACK_DLL:-}" ] && cp "$VELOPACK_DLL" "$OUT/velopack.dll"

# Qt libraries and plugins (platform, styles, image formats).
windeployqt6 --release --no-translations --no-system-d3d-compiler --no-opengl-sw "$OUT/CADMarkup.exe" >/dev/null

# Everything else the exe and those plugins load from MSYS2 (GCC runtime, OpenCascade, ...).
collect() {
  /c/msys64/usr/bin/ldd "$@" 2>/dev/null | awk '{print $3}' | grep -i '/ucrt64/' | sed 's|^/ucrt64|/c/msys64/ucrt64|' | sort -u
}
for pass in 1 2 3; do  # DLLs of DLLs
  for dll in $(collect "$OUT/CADMarkup.exe" "$OUT/cadengine.exe" "$OUT"/*.dll "$OUT"/*/*.dll); do
    [ -f "$OUT/$(basename "$dll")" ] || cp "$dll" "$OUT/"
  done
done
echo "App folder: app/$OUT ($(du -sh "$OUT" | cut -f1))"

# The folder must run on a PC without MSYS2: start it with only Windows on PATH, render
# an example offscreen, and check the screenshot came out.
if [ "$CHECK" = 1 ]; then
  tmp="$(mktemp -d)"
  if CAD_MARKUP_PROFILE="$(cygpath -w "$tmp")" PATH="/c/Windows/System32:/c/Windows" \
       /usr/bin/timeout 120 "$OUT/CADMarkup.exe" ../engine/examples/bracket.cad.json --shot "$(cygpath -w "$tmp/check.png")" \
     && [ -s "$tmp/check.png" ]; then
    echo "Check: the app folder runs without MSYS2 on PATH"
    rm -rf "$tmp"
  else
    echo "Check FAILED: the app folder does not run without MSYS2 on PATH (a DLL or plugin is missing?)" >&2
    rm -rf "$tmp"
    exit 1
  fi
fi

ISCC="/c/Program Files (x86)/Inno Setup 6/ISCC.exe"
[ -x "$ISCC" ] || ISCC="${LOCALAPPDATA:-}/Programs/Inno Setup 6/ISCC.exe"
if [ -n "${NO_INNO:-}" ]; then
  :  # release.sh packs with Velopack instead
elif [ -x "$ISCC" ]; then
  "$ISCC" //Qp "//DDist=$(cygpath -w "$DIST")" installer.iss
  echo "Installer: app/$DIST/CADMarkup-Setup.exe"
else
  echo "Inno Setup not found: install it once (winget install JRSoftware.InnoSetup) to build the installer."
fi
