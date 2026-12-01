# Overnight run (2026-12-01)

Stopped early: usage limit reached after item 3. Items 4-9 not started.

| # | item | PR | status |
|---|---|---|---|
| 1 | Desktop-only repo (web app removed, server.mjs = cad_* bridge, docs) | https://github.com/6S1P/cad-markup/pull/11 | done, merged into m2-desktop |
| 2 | Installer: deploy.sh no-MSYS2 check, running-copy guard | https://github.com/6S1P/cad-markup/pull/12 | done, merged (setup.exe not built: Inno Setup not installed) |
| 3 | App tests: test_markup, test_shot (ctest), meshes doc-op tests | see PR "App tests" | done |
| 4-9 | patterns/mirror, sketchbook, mark editing, feature refs, assemblies, speed | - | not started |

## What you need to do
- `winget install JRSoftware.InnoSetup`, then `bash app/deploy.sh` to get `app/dist/CADMarkup-Setup.exe`.
- Review/merge #7 (m2-desktop into main).

## Known issues
- Window title bar stays light in dark theme (seen in -screen.png).
- `--demo` marks used fixed positions that missed the enclosure and knob; they now snap to the model.
