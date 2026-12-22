# KiCad boards in CAD Markup: progress

> Archived implementation log. Use the [current KiCad guide](app/README.md#kicad-boards)
> for setup and live refresh, and [the handoff](docs/HANDOFF.md) for current development.

Goal: import KiCad PCBAs (any `.kicad_pcb`, KiCad 8+, one or many boards) as colored bodies with
a live link to KiCad. One PR per step. Tested on this machine with the dive computer boards
(ChargeBoard, DepthBoard, MainBoard); none of them, nor anything made from them, is in the repo.

## 1. MainBoard crash: done

- **Cause:** the ESP32-S3-MINI-1 3D model (U1) contains a crystal (XTAL3225) saved as a solid
  with a void (`BREP_WITH_VOIDS`). OCCT 7.9.3 crashes on it twice: in `ShapeFix_Solid` while
  reading (solid classifier → `Extrema_ExtCC`), and again in `BRepCheck` (classifier →
  `Geom2dAdaptor_Curve2d`) if the solid fix is turned off. Found by transferring the
  assembly's occurrences one by one (deepest first) and a gdb backtrace.
- **Fix:** `engine/src/occt_kernel.cpp` drops voids from such solids before the transfer (a void
  is a closed cavity inside a solid, invisible from outside). Every other solid and file loads
  as before. Test: `STEP import: a solid with a void ... loads as its outer shell`.
- `--shot` now waits for the STEP check and the rebuild (big boards take longer than 2.5 s).
- Result: `MainBoard_routed.step` loads in the app: 1216 solids, 15,844 faces, ~11 s rebuild
  (plus ~20 s for the crash check in the helper process).
- PR: https://github.com/6S1P/cad-markup/pull/29

**Not verified:** other OCCT versions (Ubuntu CI uses 7.6); whether other vendor models crash
in other ways. The helper-process check (`stepcheck.cpp`) still refuses any file that crashes.

## 2. Colors and component names: done

- The STEP reader (`readStep`) now reads through XCAF (`STEPCAFControl_Reader`, color + name
  mode) for every import, not only KiCad: each face gets a "look" (its color, and the
  component it belongs to). Colors come from face labels, else solid/shell labels, else the
  part, else what its instance in the assembly says. The component is the first level under
  the root assembly: `"<instance> · <part>"`, e.g. `U1 · ESP32-S3-MINI-1`, `J2 ·
  ZJY240IT010_display`; KiCad's own bodies show as `MainBoard_PCB`, `_copper`, `_silkscreen`.
- Looks travel with the faces through later features (same history as face → feature), so a
  hole cut into a board keeps the board's colors; the cut's own faces are plain grey.
- Viewer: faces in their file colors (faces that look the same share one OCCT drawer, so a
  15k-face board draws fast); hide / see-through / x-ray still work on top. Hovering a
  component shows its name as a tooltip and in the hint line under the view.
- Closing the window now always quits (a tooltip still on screen kept Qt running unseen).
- CLI `--mesh` lists each face's `color` and `component`.
- Tests: a tiny made-up assembly `engine/tests/fixtures/colored_assembly.step` (+ its generator):
  colors (incl. one face override), names, and looks kept through a cut.
- Checked by hand (screenshots): ChargeBoard, DepthBoard (light + dark), MainBoard (hover →
  `J2 · ZJY240IT010_display`), and an assembly with the board see-through.
- PR: https://github.com/6S1P/cad-markup/pull/30

**Not verified / limits:** an import *added onto* an existing body (op `add`) loses its colors
(the boolean only reports where the body's faces went); an import that starts its part (the
normal case, and what step 3 does) keeps them. STEP files with layers or visibility flags are
read as fully visible.

## 3. Import a .kicad_pcb: done

- Drop a `.kicad_pcb` on the window, File > Import (or Open), `cadmarkup board.kicad_pcb`, or
  Claude's `cad_open` with its path: KiCad exports it to STEP in the background (`kicad-cli pcb
  export step --force --subst-models --include-tracks --include-pads --include-silkscreen`, only
  the options that kicad-cli has, so KiCad 8 works too), the STEP is checked in the helper
  process (now also without blocking: `stepcheck::checkLater`), then the board becomes a new
  assembly part named after the file, placed 10 mm to the right of what is there (since changed:
  see "Placement" below). What was in
  the model before becomes part "Part 1". The import feature keeps `"source"`: the board path.
- `cad_edit`: an import feature whose `file` is a `.kicad_pcb` (insert, or `set file`) is
  exported first and gets the STEP as `file` and the board as `source`.
- kicad-cli is found via `KICAD_CLI`, `PATH`, then `Program Files\KiCad\<version>\bin` and
  `%LOCALAPPDATA%\Programs\KiCad\<version>\bin` (newest version first). Without KiCad: a message
  that says what to install and where it looked.
- Cache: `<cache>/kicad/<board>-<path hash>-<size+date hash>.step` (`CAD_MARKUP_PROFILE/cache`
  for test instances); a board that didn't change opens without KiCad; a new export deletes
  that board's older ones.
- Fixed on the way: Qt's HTTP server dropped any tool call that ran longer than 15 s (its
  keep-alive timeout), so long `cad_open` / `cad_edit` replies came back empty. The bridge
  (`server.mjs`) also waits up to 15 min for `cad_open` / `cad_edit` instead of 60 s.
- Tests: `test/tiny.kicad_pcb` (a made-up 30 × 20 mm board with a track and silkscreen) and
  `app/tests/test_kicad.cpp`: finding kicad-cli, cache names, a real export when KiCad is installed.
- Checked by hand: ChargeBoard from the command line (screenshot); MainBoard, ChargeBoard and
  DepthBoard one after the other through `cad_open` on a test instance (three parts, colored,
  side by side: screenshot); `cad_edit` set file → board; a missing board; KiCad hidden.
  First MainBoard export ~30 s, then ~45 s to check and build; cached, ~15–25 s.
- PR: https://github.com/6S1P/cad-markup/pull/31

**Not verified:** KiCad 8 or 9 (only 10.0.6 is installed; options are picked from `--help`);
the "not installed" message box seen on screen (its text is unit-tested); macOS/Linux paths.

## 4. Live link to KiCad: done

- The app watches every board an import came from (`"source"`). When KiCad saves it, the app
  waits 1.5 s (KiCad writes in steps; a file replaced on save is watched again), exports it in
  the background and points every import of that board at the new STEP: one undoable edit
  "Update <board> from KiCad". The part keeps its placement; the view doesn't move. The status
  line says "Updated <board> from KiCad (the board was saved)" for 10 s.
- Opening a saved model: boards that changed since (or whose cached STEP is gone, e.g. on
  another PC) are exported again right away. A board that isn't on this PC is left alone.
- Right-click a part (in the view or the tree) → **Refresh from KiCad** (only on parts with a
  board).
- One export per board at a time; a save during an export runs one more afterwards.
- Checked by hand: a copy of `test/tiny.kicad_pcb` edited while the app ran (30 → 50 mm wide,
  updated in ~10 s); a saved model whose board changed and whose STEP was gone (updated on
  open: screenshot); the menu action; a **copy** of the DepthBoard project with J1 moved in the
  file (updated 12 s after saving: before/after screenshots). The real boards were not touched.
- PR: https://github.com/6S1P/cad-markup/pull/32

**Not verified:** saving from the KiCad GUI itself (tested by writing the file; KiCad saves
through a temp file + rename, which the re-watch handles, but I didn't click Save in KiCad);
the menu entry on screen (it's in the code paths I ran, but menus don't show in `--shot`).

## 5. Docs and the playbook for Claude: done

- `app/README.md`: a "KiCad boards" section (how to bring one in, kicad-cli lookup, cache,
  live link, timings) and the new files in the code map. `engine/README.md`: the `import`
  feature (colors, components, voids, `source`) and the `component` selector.
- `app/ai/modeling-playbook.md`: "KiCad boards (PCB assemblies)": boards are references, find
  things with `cad_select`, numbers into parameters, enclosure at the origin, clearances,
  connector openings (incl. plug overmolds), standoffs (inserts / self-tapping holes), ledges.
- To make that work: selector `{"component": "J1"}` (engine), and `cad_select` now gives each
  face's component and the matched faces' bounding box. Checked on ChargeBoard: J1's front
  face, the PCB top (z 1.51), and the list of references when one doesn't exist.
- PR: https://github.com/6S1P/cad-markup/pull/33

## Placement: KiCad's origin (decided 2026-12-03)

- New boards get no placement: each sits at its KiCad coordinates, as kicad-cli exports it.
  Boards laid out to line up in one KiCad coordinate system line up here too; boards from
  separate projects drawn near the same page spot overlap (ChargeBoard and DepthBoard do):
  move one with right-click → Move or turn…, or ask Claude.
- Checked: MainBoard, ChargeBoard, DepthBoard imported through `cad_open`, no `at` on any part
  (screenshot).
- PR: https://github.com/6S1P/cad-markup/pull/34

## Status: all five steps are done

Everything asked for is merged into `main`. The app you run from `CADSketch-update` is not
updated (I didn't touch it); a release build will pick it up.

## Open questions (for you)

1. **Imports added onto a body** (`op: add`) lose their colors. Only matters if someone fuses a
   board into a solid, which the playbook says not to do. Worth fixing?
2. **Big boards are slow the first time** (MainBoard: ~30 s export + ~45 s check and load,
   mostly the crash check in the helper process loading it a second time). The check could be
   skipped for STEP files KiCad just wrote with this same kernel version, saving ~20 s. Your
   call: it's a safety net.
3. Not tested: KiCad 8/9, saving from the KiCad GUI (I wrote the file from a script), macOS /
   Linux kicad-cli paths, Ubuntu CI (OCCT 7.6) with the new XCAF libraries.
