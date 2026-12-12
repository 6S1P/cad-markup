# Usability audit: can a user actually make each feature?

Charlie, 2026-12-13: "make sure all the SolidWorks features are actually usable from a user's
perspective: everything a user would need is clear and present for each feature they create."

How it was checked: every command on the Features tab and the assembly commands, run in the app
the way a user would (`CAD_MARKUP_DEMO_COMMANDS`, `--shot`). Each one was run first **with nothing
selected**, then with the selection it needs, and its PropertyManager was read as a user would read it.
Models: `engine/examples/bracket.cad.json`, `box_and_lid.cad.json`. Checked on Linux (Qt 6.4);
fonts differ a little from Windows, so widths and truncation need one look on Windows.

## Fixed in the `pm-usability` PR

| Problem | Where it showed up | Now |
|---|---|---|
| A command clicked without its selection did nothing visible; only a grey note in the status bar | Extrude, Extruded Cut, Revolve, Revolved Cut, Sweep, Loft, Rib, Wrap, Base Flange, Structural Member, Knit, Linear / Circular Pattern, Mirror, Mid Plane, Flat Pattern, Mate, Move with Triad, Motion Study | The PropertyManager area opens a prompt: what the command needs, the sketches or features that can be used (drop-down or checklist), ✓ to continue. Sweep asks for profile and path separately; Loft keeps the order you check. Pick-on-the-model commands (Mate, Mid Plane, Triad, Motion) say exactly what to click |
| Fields for other end conditions showed under Blind, filled with `null` (a bug: folding groups re-showed rows the feature had hidden) | Extrude (Vertex, Surface, Offset), Hole (Depth under Through all) | Hidden rows stay hidden; `EditFeaturePanel::setFieldVisible` |
| Empty optional values showed the word `null` | Sweep twist / end size, Circular Pattern angle, Plane angle, Cavity parting plane, Extrude Direction 2 / draft / thin | Empty box with an "optional" placeholder; clearing a box removes the value |
| Lists typed as JSON (`["base_holes"]`) | Linear / Circular Pattern, Mirror (features), Loft and Knit (sketches) | Checklists of the features / sketches before this one |
| Axes typed as text (`x`, or "x / y / z, an axis id, or JSON") | Linear Pattern direction, Circular Pattern axis, Axis feature | Drop-down: X / Y / Z axis, reference axes, and any custom value kept |
| Points typed as JSON (`[[0,0]]`, `[0,0,0]`) | Hole centers, Coordinate System, Point | Plain `x, y` / `x, y, z` text (`10, 5; 20, 5` for several holes), labeled with units |
| Raw selector rows (`midplane › 0 › ids`) and meaningless Offset / Angle | Mid Plane | One line: halfway between the two faces you picked, and how to change them |
| A new pick-based feature opened in red with "Ask AI to fix" before anything was picked | Shell, Draft, Thicken, Edge Flange (Fillet / Chamfer were already quiet) | A blue hint: "Click the faces to remove on the model…"; no AI button |
| The PropertyManager shared the left panel with the tree's filter box and an empty strip, so it scrolled | Every feature edit | The options get the full height, as the comment in the code already intended |
| Names and long values showed their end (`-Extrude1`, `se-Flange1`) | Name field of every feature | Text boxes show the start |
| Kernel messages | Revolve: `BRep_API: command not done (StdFail_NotDone)`; Hole: "the cut removes nothing … try "direction": "both"" | Said in the panel's own words, with what to change; the kernel's text stays in the tooltip |
| Check boxes in lists drew as black squares, checked or not | Any checklist | Outlined when off, filled with the accent color when on |

## Still to do (not in this PR)

Ordered by how much they get in a user's way.

1. **Hole placement.** A new hole goes on the XY plane at 0, 0, which usually misses the part. The
   panel now says so, but SolidWorks' Hole Wizard flow is: click a face, then click where the holes
   go. Needed: start on the picked face, place centers by clicking on it, show them as points.
2. **Distance and Angle mates have fixed values** (5 mm, 90°) and no PropertyManager to type them in.
   "Edit the distance in the part's mates" isn't discoverable. Needed: a small Mate PropertyManager
   (type, value, flip, the two faces).
3. **Other errors in the engine's words.** Examples: Loft "the add produced an invalid solid", Wrap
   "the wrap sketch plane must be parallel to the cylinder's axis", Sweep "the path sketch needs an
   open contour". They are correct but don't say what to do in the UI. A pass over
   `engine/src/features.cpp` messages, each with a suggestion that names a field in the panel.
4. **Direction by picking.** Linear pattern direction, circular pattern axis, draft neutral plane:
   SolidWorks lets you click an edge, axis or face. Here: a drop-down of global and reference axes, or
   a "use the selected face" button (draft). Add "use the selected edge" for directions.
5. **Wrap: cylinder face.** It starts on `{"type": "cylinder"}` (the first cylinder). It works, but the
   panel should say which face it took, and highlight it.
6. **Narrow panel.** At the default 270 px, drop-downs like "XY — global top plane" and labels like
   "Hole centers (x, y in mm; ; between holes)" are cut. Check on Windows fonts; consider a wider
   default while a PropertyManager is open, or labels above boxes.
7. **Sketch tab, Evaluate tab, drawings, display states** were not audited this round (Display
   States opens a dialog the screenshot runner can't drive). Same method: run each tool cold, then
   with its selection.
8. **Reference Plane** with nothing selected silently uses XY + 10 mm; say which reference it used.
