# KiCad boards in CAD Markup: progress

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

## Open questions

- None yet.
