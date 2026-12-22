# Manual modeling (SolidWorks-style) — plan and status

> Historical implementation notes. Manual tools are available through **View → Show all
> modeling tools**. See the [app guide](../app/README.md#modeling-by-hand-solidworks-style)
> and the [current workflow](HANDOFF.md).

Charlie wants to model by hand as well as through Claude, with a UI "as close to SolidWorks as
possible", smooth and fast. The model file stays the single source of truth: everything made by
hand is ordinary features in the document, so Claude can edit it too and the other way round.
Layout and workflow follow SolidWorks conventions; icons and artwork are our own.

Status: all of it is on `main` (merged together in #85, 2026-12-08).
App tests: windows are invisible in `--shot` runs (PR #65); never run them on screen.

## Gaps (follow-ups of earlier PRs)
- [x] Gap 2: STEP import content in the rebuild key -> #63 (base reference-import)
- [x] Gap 3: lint mating values -> #64 (base model-lint)
- [x] Gap 1: sub-assembly parts nest in the tree -> #66 (base sub-assemblies)

## M1. Shell
- CommandManager: tab bar above the stage (Features / Sketch / Evaluate / Markup), big icon
  buttons with text under them.
- PropertyManager: while a command or edit runs, the left panel shows the feature's options
  full height with a header (name, OK ✓ / Cancel ✗), instead of the tree.
- Confirmation corner: ✓ / ✗ in the top-right of the 3D view while a command runs.
- Mouse/keys: middle rotate, Ctrl+middle pan, Shift+middle zoom, double-middle fit; F fit,
  Ctrl+1..8 standard views (front, back, left, right, top, bottom, iso, normal to),
  Space = view orientation menu, S = shortcut toolbox at the cursor, Enter = repeat last
  command, Esc = cancel.

## M2. Sketch
- Sketch on a selected plane or planar face (or pick one after clicking Sketch); view turns
  normal to it.
- Tools: line (chained), centerline (construction / reference line), rectangle (corner,
  center), circle, arc (3-point, tangent), slot, polygon, point.
- Inferencing while drawing: snap to endpoints/midpoints/centers/origin, horizontal/vertical
  guides; automatic relations (horizontal, vertical, coincident).
- Trim, extend, offset, mirror entities, sketch fillet/chamfer, convert entities.
- Under-defined blue, fully defined black (definition analysis exists).
- Reference (construction) lines first-class: toggle "For construction".

## M3. Core features
- Extruded Boss/Base and Extruded Cut: Blind, Through All, Mid-Plane, reverse, (Up to Next /
  Up to Surface where the engine supports it), draft later.
- Revolved Boss/Cut (axis = a centerline in the sketch).
- Fillet, Chamfer with edge/face picking.
- Live yellow preview while editing values; drag arrow handle for depth.

## M4. The rest
- Hole Wizard (simple/counterbore), Shell, Linear/Circular pattern, Mirror.
- Reference geometry: planes (offset, angle, 3 points) and axes as real features.
- Double-click a feature: its dimensions in the 3D view; edit in place.
- Rollback bar drag, Edit Feature / Edit Sketch from the tree and the 3D view.

## Status
(updated as work lands)
- M1 shell -> #67 (base integration)
- M2 sketch -> m2-sketch (base m1-shell): plane/face sketches, line chains, centerline, rectangles, circle, 3-point arc, slot, polygon, point, snapping (ends, centers, origin, H/V), trim, extend, offset, mirror, sketch fillet, For construction. Not yet: tangent arc, automatic relations, sketch chamfer, convert entities.
- M3 core features -> m3-features (base m2-sketch): end conditions Blind / Through All / Mid-Plane + Reverse, revolve about a sketch centerline. Not yet: yellow preview body, depth drag arrow.
- M4 reference geometry -> m4-refgeometry (base m3-features): plane and axis features, shown in the view, usable as sketch / mirror planes and pattern axes. Not yet: Hole Wizard counterbore, edit dimensions in the 3D view, rollback bar drag.
- M4 Hole Wizard counterbore -> m4-counterbore (base m4-refgeometry).
- M4 rollback bar drag -> m4-rollback-bar (base m4-counterbore).
- M3 yellow preview -> m3-preview (base m4-rollback-bar).
- M3 depth drag arrow + M4 edit depth in place -> m3-depth-handle (base m3-preview): an open extrude shows an arrow on the part, as long as its depth with a "N mm" label; drag its tip to change the depth, double-click it to type one (a depth set by a parameter changes that parameter). Other dimensions are still edited in the PropertyManager.
