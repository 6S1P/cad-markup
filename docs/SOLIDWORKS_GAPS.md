# SolidWorks gaps: the full list (Charlie, 2026-12-07: "do all in this list")

Rules: one branch + PR per item (stacked on the previous), never merge, never ask, keep it fast,
test windows stay off-screen. Big items ship a working core first, noted under "later".
Status: todo / doing / PR #n.

## Critical
1. Automatic sketch relations while drawing (H / V / coincident) - PR sw-gaps-1-7
2. Fully-defined indicator (blue / black lines, "Under defined" in the status bar) - already there
3. Convert Entities / Offset Entities from model edges - PR sw-gaps-1-7
4. Tangent arc, sketch chamfer - PR sw-gaps-1-7
5. Smart Dimension: line-point, angle between lines, circle diameter by clicking it - already there
6. Extrude end conditions: Up To Vertex / Surface / Next, Offset From Surface, Direction 2, draft while extruding, thin feature - PR sw-gaps-1-7 (Up To Next later)
7. Sweep and Loft - PR sw-gaps-1-7 (guide curves, twist later)
8. Fillet: variable radius, face fillet (all edges of a face), chamfer distance-distance - todo
9. Draft feature - todo
10. Rib, Wrap - todo
11. Stable references: missing-reference warnings instead of silently moved picks - todo
12. Undo / redo inside a feature edit (per field) - todo
13. Rebuild-error icons in the tree + "What's wrong" list - todo

## Big quality gaps
14. Triad / drag handles (section plane, bodies) - todo
15. Instant3D: drag faces, dimensions in the 3D view - todo (extrude depth arrow done, #74)
16. Select Other - todo
17. Preselection highlight on hover - todo
18. View selector cube, Normal To, view history back / forward - todo
19. Hide / Show bodies, Isolate, display states - todo
20. Assembly mates (coincident, concentric, distance, angle) and dragging parts - todo
21. Interference / clearance detection - todo
22. Exploded views - todo
23. Edit Part in context (others faded, reference their geometry) - todo
24. Flexible sub-assemblies (motion) - todo
25. Reference planes: normal to curve, midplane; coordinate systems; reference points - todo
26. 3D sketch - todo
27. Measure: XYZ deltas, min / max distance, face area / perimeter, history - todo (face-aware measure in #75)
28. Mass properties (material, mass, center of gravity, moments) - todo
29. Section properties, draft / undercut / thickness analysis - todo

## Workflow and feel
30. Configurations / design tables - todo
31. Equations manager - todo
32. Feature tree search / filter, drag into folders - todo
33. Right-click context toolbar on faces - todo
34. Mouse gestures - todo
35. Customizable keyboard shortcuts - todo
36. Appearances / textures - todo
37. Drawings (2D views, dimensions, PDF / DXF) - todo
38. Sheet metal, weldments, mold tools, surfacing (knit, trim, thicken) - todo
39. Pack and Go / file references - todo

## Smaller
40. Rebuild progress + cancel - todo
41. Math and units in number boxes (10/2+3, 1in) - todo
42. Hover tooltips with feature dimensions - todo
43. Double-click a feature in the 3D view shows its dimensions - todo
44. Esc backs out one step at a time - todo
45. PropertyManager polish: collapsible group boxes, icons - todo
