# SolidWorks gaps: the full list (Charlie, 2026-12-07: "do all in this list")

> Historical comparison. For current controls see [manual modeling](../app/README.md#modeling-by-hand-solidworks-style).
> Native CAD reconstruction is a separate [roadmap](EXPORT_PLAN.md).

Status: every item below is on `main` (the stacked PRs were merged together in #85, 2026-12-08).

## Critical
1. Automatic sketch relations while drawing (H / V / coincident) - PR #76
2. Fully-defined indicator (blue / black lines, "Under defined" in the status bar) - already there
3. Convert Entities / Offset Entities from model edges - PR #76
4. Tangent arc, sketch chamfer - PR #76
5. Smart Dimension: line-point, angle between lines, circle diameter by clicking it - already there
6. Extrude end conditions: Up To Vertex / Surface / Next, Offset From Surface, Direction 2, draft while extruding, thin feature - PR #76; Up To Next PR #80
7. Sweep and Loft - PR #76; twist and end size PR #80 (guide curves not planned: a loft through sketches or an end size covers it)
8. Fillet: variable radius, face fillet (all edges of a face), chamfer distance-distance - PR #77
9. Draft feature - PR #77
10. Rib, Wrap - PR #77; true unrolled wrap PR #80 (projection still there as an option)
11. Stable references: missing-reference warnings instead of silently moved picks - PR #77
12. Undo / redo inside a feature edit (per field) - PR #77
13. Rebuild-error icons in the tree + "What's wrong" list - PR #77

## Big quality gaps
14. Triad / drag handles (section plane, bodies) - PR #78 (section plane arrow; Instant3D depth arrow); free triad on assembly parts PR #81, on a single body (a Move Body feature) PR #82
15. Instant3D: drag faces, dimensions in the 3D view - PR #78 (pick an extrude face: drag its arrow); fillet radius, chamfer distance and shell thickness arrows PR #82
16. Select Other - PR #78
17. Preselection highlight on hover - already there
18. View selector cube, Normal To, view history back / forward - PR #78 (view cube, Previous / Next View; Normal To already there)
19. Hide / Show bodies, Isolate, display states - PR #78 (Isolate; hide / show already there); display states PR #81 (named hidden / see-through / exploded sets)
20. Assembly mates (coincident, concentric, distance, angle) and dragging parts - PR #78 (coincident, concentric, distance); angle, parallel, perpendicular mates and dragging parts with the triad PR #81
21. Interference / clearance detection - PR #78
22. Exploded views - PR #78
23. Edit Part in context (others faded, reference their geometry) - PR #78
24. Flexible sub-assemblies (motion) - PR #78 (sub-assembly mates through its parts); Motion Study PR #81 (a motor turns a part about its round face's axis, stops at the first collision; gravity / springs not planned)
25. Reference planes: normal to curve, midplane; coordinate systems; reference points - PR #78
26. 3D sketch - PR #78 (3D polyline with rounded corners as a sweep path); drawing it by hand (click points on the model or in space) PR #82
27. Measure: XYZ deltas, min / max distance, face area / perimeter, history - PR #78 (XYZ deltas, face area / perimeter, min distance; history = the Marks list)
28. Mass properties (material, mass, center of gravity, moments) - PR #78
29. Section properties, draft / undercut / thickness analysis - PR #78 (section area / center, draft analysis); thickness and undercut analysis PR #82

## Workflow and feel
30. Configurations / design tables - PR #79 (named configurations: parameter values + suppressed features, edited as a design table)
31. Equations manager - PR #79 (Equations command opens the Parameters tab: names, expressions, values, where used)
32. Feature tree search / filter, drag into folders - PR #79 (filter box; drop features onto a folder; Move to folder was already there)
33. Right-click context toolbar on faces - PR #79 (icon row at the top of the right-click menu)
34. Mouse gestures - PR #79 (Shift + right-drag flick: 8 directions pick a view)
35. Customizable keyboard shortcuts - PR #79
36. Appearances / textures - PR #79 (colors per feature or part); textures PR #82 (brushed metal, wood, carbon fiber, checker; image files not planned)
37. Drawings (2D views, dimensions, PDF / DXF) - PR #79 (front / top / right / iso views, hidden lines, overall dimensions, title block, PDF and DXF); section view A-A with hatching, detail view at twice the scale, top view sizes and hole diameters PR #82 (picking where the section / detail goes is not planned: through the middle / the busiest spot)
38. Sheet metal, weldments, mold tools, surfacing (knit, trim, thicken) - PR #79 (base and edge flange with bend radius, structural member tubes, mold core / cavity with shrinkage, Thicken); flat pattern with K-factor, mitered tube corners, Knit (sketch regions as surface patches) and Trim (by a plane) PR #80 (flat pattern ignores cuts made after the flanges; trim by a curved surface not planned)
39. Pack and Go / file references - PR #79

## Smaller
40. Rebuild progress + cancel - PR #79 (progress bar, Stop button and Esc)
41. Math and units in number boxes (10/2+3, 1in) - PR #78
42. Hover tooltips with feature dimensions - PR #78
43. Double-click a feature in the 3D view shows its dimensions - PR #78 (double-click opens the edit and shows its dimensions)
44. Esc backs out one step at a time - PR #78
45. PropertyManager polish: collapsible group boxes, icons - PR #79 (collapsible group boxes with icons, fold state remembered)
