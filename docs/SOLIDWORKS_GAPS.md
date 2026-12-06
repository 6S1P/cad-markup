# SolidWorks gaps: the full list (Charlie, 2026-12-07: "do all in this list")

Rules: one branch + PR per item (stacked on the previous), never merge, never ask, keep it fast,
test windows stay off-screen. Big items ship a working core first, noted under "later".
Status: todo / doing / PR #n.

## Critical
1. Automatic sketch relations while drawing (H / V / coincident) - PR #76
2. Fully-defined indicator (blue / black lines, "Under defined" in the status bar) - already there
3. Convert Entities / Offset Entities from model edges - PR #76
4. Tangent arc, sketch chamfer - PR #76
5. Smart Dimension: line-point, angle between lines, circle diameter by clicking it - already there
6. Extrude end conditions: Up To Vertex / Surface / Next, Offset From Surface, Direction 2, draft while extruding, thin feature - PR #76 (Up To Next later)
7. Sweep and Loft - PR #76 (guide curves, twist later)
8. Fillet: variable radius, face fillet (all edges of a face), chamfer distance-distance - PR #77
9. Draft feature - PR #77
10. Rib, Wrap - PR #77 (wrap projects; true unrolled wrap later)
11. Stable references: missing-reference warnings instead of silently moved picks - PR #77
12. Undo / redo inside a feature edit (per field) - PR #77
13. Rebuild-error icons in the tree + "What's wrong" list - PR #77

## Big quality gaps
14. Triad / drag handles (section plane, bodies) - PR #78 (section plane arrow; Instant3D depth arrow; free triad for bodies later)
15. Instant3D: drag faces, dimensions in the 3D view - PR #78 (pick an extrude face: drag its arrow; more dimension types later)
16. Select Other - PR #78
17. Preselection highlight on hover - already there
18. View selector cube, Normal To, view history back / forward - PR #78 (view cube, Previous / Next View; Normal To already there)
19. Hide / Show bodies, Isolate, display states - PR #78 (Isolate; hide / show already there; display states later)
20. Assembly mates (coincident, concentric, distance, angle) and dragging parts - PR #78 (coincident, concentric, distance; angle mates and dragging later)
21. Interference / clearance detection - PR #78
22. Exploded views - PR #78
23. Edit Part in context (others faded, reference their geometry) - PR #78
24. Flexible sub-assemblies (motion) - PR #78 (sub-assembly mates through its parts; motion later)
25. Reference planes: normal to curve, midplane; coordinate systems; reference points - PR #78
26. 3D sketch - PR #78 (3D polyline with rounded corners as a sweep path; drawing it by hand later)
27. Measure: XYZ deltas, min / max distance, face area / perimeter, history - PR #78 (XYZ deltas, face area / perimeter, min distance; history = the Marks list)
28. Mass properties (material, mass, center of gravity, moments) - PR #78
29. Section properties, draft / undercut / thickness analysis - PR #78 (section area / center, draft analysis; thickness and undercut later)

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
41. Math and units in number boxes (10/2+3, 1in) - PR #78
42. Hover tooltips with feature dimensions - PR #78
43. Double-click a feature in the 3D view shows its dimensions - PR #78 (double-click opens the edit and shows its dimensions)
44. Esc backs out one step at a time - PR #78
45. PropertyManager polish: collapsible group boxes, icons - todo
