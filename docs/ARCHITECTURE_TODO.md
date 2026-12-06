# Architecture to-do (speed, large assemblies, agent use)

From an architecture review on 2026-12-06 (dev.8). Nothing here is started.

## Decisions
- **Plain numbers in sketches are fixed** (2026-12-06). A number typed in a sketch (by the user
  or Claude) counts as a dimension: shown fully defined, not draggable; change it by editing the
  value. Only geometry sketched by hand and never given a value is free, and the editor marks
  that in the file ("free" mark per value): free values show blue and drag; giving a value
  (Claude writes it, the user types it, or Smart Dimension) removes the mark and fixes it.
  Partly defined works per value (a line with a length dimension drags but keeps its length).
  Claude writes "free" only when it deliberately leaves geometry for the user to drag. Applies to the sketch-definition work (branch `sketch-definition-display`),
  which treated numbers as movable.
- **One sketch solver** for dragging and rebuilding: sketch Stage 2 replaces the engine's
  sequential relations instead of adding a second solver.

## Plan of attack (2026-12-06)
0. Finish sketch Stage 1 (fixed-number rule, Eigen in vcpkg/CI/docs, all tests, PR). Done: PR #44.
1. Agent speed: #15, #16, #17, #19; compare turns.log before/after.
2. Base: PR CI; #1 (per-part results); #2 (disk cache); #6; time limits in tests.
3. Sketch Stage 2 (one solver, dragging), Stage 3 (Smart Dimension + playbook).
4. #12 skeleton, #14 lint, #13 flex test, #18.
5. #8, #11, #10, #7, then #3-5.

## Speed and large assemblies
1. **Redraw only the parts that changed.** An edit already rebuilds only the changed part's
   geometry (per-part cache), but the viewer re-meshes and redisplays every part
   (`Viewer::showResult` removes all presentations), KiCad boards included (~20k faces).
   Fix: the engine returns one result per part (shape, placement, face list, cache key) instead
   of one merged compound with global face indices; the viewer keeps each part's presentation
   and redisplays only parts whose cache key changed (a placement-only change just moves it).
   Face references become (part, face). Do this first: the items below build on it.
   Design note: make each part result a self-contained package (shape data, faces, colors, cache
   key, placement) that could be sent to another process. Later, the engine can then move to its
   own process (an OpenCascade crash restarts the engine, not the app) as a small change instead
   of a redesign. Not urgent: crash recovery exists; do it when kernel crashes start to hurt.
2. **Keep rebuild results longer.** The cache holds only the latest rebuild, so undo rebuilds.
   Keep recent steps in memory, and save part results to disk under their cache key so opening
   a model (and re-reading STEP / KiCad imports) is fast.
   Measured 2026-12-06, cold engine run on the dive computer case: ~11 s without the MainBoard
   (DepthBoard import 2.3 s, case cuts ~0.3 s each); with the MainBoard (and a KiCad re-export
   when its cached STEP is gone) likely 20-30 s. Store results in the app cache folder (next to
   `cache/kicad`), never in the .cad.json (it stays a small recipe). Expect tens of MB per big
   model (mostly boards); safe to delete; prune old entries (keep the last few per model).
3. **Build parts in parallel.** Parts don't depend on each other; build them on separate
   threads (one kernel per thread, per the engine's limits).
4. **Reuse repeated parts (instancing).** The same part used twice is built once and drawn twice.
5. **Lightweight imported boards.** Show bought parts / KiCad boards as a display mesh, loading
   the exact geometry only when a feature needs it.
6. **Cheaper geometry check.** `requireValid` runs after every boolean on the whole body;
   check once at the end, or only after fillet/shell. (Also in AGENT_SPEED.md #8.)

## Single-file assembly (keep it the default; fix its weak spots)
7. **Reference import.** A part can point to a part in another .cad.json ("part `window` from
   `display.cad.json`") instead of a copy: read-only here, edited at its source. Extends the
   existing `import` feature. For reused and bought parts.
8. **Scoped parameters.** Each part has its own parameters (`bezel.wall_t`), plus a small shared
   set for values that really are shared (`case_w`, gasket sizes). Changing a shared value shows
   which parts it affects.
9. **Per-part loading for Claude.** Claude gets an overview and reads only the part it works on.
10. **Part revisions.** Each part entry carries `"rev": "C"` in the same file. On release, store each
    part's cache key with its rev; a part whose key changed shows "modified since rev C"; the next
    release bumps only modified parts. Exports carry the rev (`Bezel_revD.step`). Git stays the
    history; revs are labels on top. Needs #1 (per-part cache keys).
11. **Sub-assemblies.** Parts can nest ("Display module" = window + mask + bezel), placed as one unit.

## Modeling practice (Claude models like a pro ME; uses the single file)
12. **Skeleton first.** The first part of the file is a skeleton: key interfaces and envelope
    (PCB outline, window size, gasket line, overall size) as parameters/sketches. Parts reference
    the skeleton, not each other. Same file, so no external links to break; one skeleton change
    updates every part in one rebuild. Playbook: build the skeleton before any part.
13. **Flex test.** A tool that pushes key parameters to their min/max, rebuilds, and reports what
    breaks: feature errors, and assembly-level checks that the single file makes cheap (parts
    overlapping, clearances held, mating interfaces still matching). Claude runs it after a build;
    the result shows whether the model is robust.
14. **Model lint.** The engine flags bad modeling practice: sketch on a fillet/chamfer face,
    reference to a cosmetic feature, fillets mid-tree, the same literal typed in several places
    (should be a parameter), unnamed features. Across parts: a value hard-coded in two parts
    (should be in the skeleton), a part referencing another part instead of the skeleton, mating
    values that should match but don't (groove vs O-ring).

## Agent use
`turns.log` (15 turns, 2026-12-03/04): edit turns take 2.5-12 min, often 1-2+ min before the
first tool call, ~30-50 s per tool call, 2-26 calls per turn. The engine (<1 s) and the bridge
(ms) are not the bottleneck; model time per step is.

15. **Only CAD tools in app chats.** `claudeprocess.cpp` passes `--mcp-config` but not
    `--strict-mcp-config`, so every user connector (KiCad: 250 tools, Fusion, ...) loads into
    every app chat and is re-sent on every step; a failing connector can also delay startup.
    Add `--strict-mcp-config`; add KiCad only when a message needs it. (AGENT_SPEED.md #6.)
16. **Model per job.** Every turn uses the default (largest) model at default effort. Small edits
    (mark + value, param change, fillet): fast model, low effort. New part or vague request: big
    model, high effort, to plan; build steps back on the fast model. User override per chat stays.
    Biggest gain. (AGENT_SPEED.md #5.)
17. **Batch simple steps.** Playbook: steps that belong together go in one cad_edit (sketch +
    extrude, feature + its pattern); fillets stay a last step. About half the round trips.
18. **Everything up front, smaller elsewhere.** Every message carries the full summary of all
    features, but not the details of the part being edited, so Claude still calls cad_read /
    cad_select. Send: marks, selection, the full features of the part being edited, a one-line
    summary per other part, the last change report. Claude reads other details on demand.
19. **Drop noisy warnings.** "this makes 1216 separate bodies" on imported boards is expected,
   not a problem; don't report it.
