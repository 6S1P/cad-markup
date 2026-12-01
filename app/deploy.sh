#!/usr/bin/env bash
# Builds the app and collects it with every DLL it needs into app/dist/CAD Markup/,
# then (if Inno Setup is installed) makes the installer app/dist/CADMarkup-Setup.exe.
# Run from Git Bash or the MSYS2 UCRT64 shell:  bash app/deploy.sh
set -euo pipefail
cd "$(dirname "$0")"
UCRT=/c/msys64/ucrt64
export PATH="$UCRT/bin:$PATH"

cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build build

OUT="dist/CAD Markup"
rm -rf dist
mkdir -p "$OUT"
cp build/cadmarkup.exe "$OUT/CADMarkup.exe"
cp icon.ico "$OUT/"

# Qt libraries and plugins (platform, styles, image formats).
windeployqt6 --release --no-translations --no-system-d3d-compiler --no-opengl-sw "$OUT/CADMarkup.exe" >/dev/null

# Everything else the exe and those plugins load from MSYS2 (GCC runtime, OpenCascade, ...).
collect() {
  /c/msys64/usr/bin/ldd "$@" 2>/dev/null | awk '{print $3}' | grep -i '/ucrt64/' | sed 's|^/ucrt64|/c/msys64/ucrt64|' | sort -u
}
for pass in 1 2 3; do  # DLLs of DLLs
  for dll in $(collect "$OUT/CADMarkup.exe" "$OUT"/*.dll "$OUT"/*/*.dll); do
    [ -f "$OUT/$(basename "$dll")" ] || cp "$dll" "$OUT/"
  done
done
echo "App folder: app/$OUT ($(du -sh "$OUT" | cut -f1))"

ISCC="/c/Program Files (x86)/Inno Setup 6/ISCC.exe"
[ -x "$ISCC" ] || ISCC="$LOCALAPPDATA/Programs/Inno Setup 6/ISCC.exe"
if [ -x "$ISCC" ]; then
  "$ISCC" //Qp installer.iss
  echo "Installer: app/dist/CADMarkup-Setup.exe"
else
  echo "Inno Setup not found: install it once (winget install JRSoftware.InnoSetup) to build the installer."
fi
