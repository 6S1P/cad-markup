# cadengine

The parametric CAD engine for CAD Markup's AI-first modeler. It turns a `.cad.json`
feature tree into an exact solid (OpenCascade B-rep), reports per-feature status with
fix suggestions, and exports STEP, STL and a viewer mesh. The [Qt desktop app](../app/README.md) uses the engine for
interactive edits and exposes CAD tools to Codex and Claude.

- **C++17 + OpenCascade (OCCT).** OCCT stays behind `src/kernel.h` (the `Kernel`
  interface). Only `src/occt_kernel.cpp` includes OCCT headers, so the kernel can be
  swapped later.
- **`.cad.json` is the single source of truth.** Kernel-neutral: ordered features with
  permanent ids, parameters, a version number.
- **Every face knows which feature made it.** That powers "circle a face, edit the right
  feature".
- **Edges and faces are picked by rules** (selectors), never by fragile indices.
- **Incremental rebuild.** Each step is cached; editing a value only rebuilds from the
  first feature that uses it.
- **Clear errors.** e.g. `fillet r=12 failed on 4 edges` + `largest radius that works on
  these edges is about 9.9 mm`.

## Build

### Windows: MSYS2 (what the tests were run with)

Install [MSYS2](https://www.msys2.org/) (default `C:\msys64`), then in any shell:

```sh
C:\msys64\usr\bin\bash.exe -lc "pacman -S --needed --noconfirm mingw-w64-ucrt-x86_64-{gcc,cmake,ninja,opencascade,nlohmann-json,eigen3,doctest}"
```

Build and test from Git Bash (or the MSYS2 UCRT64 shell):

```sh
export PATH=/c/msys64/ucrt64/bin:$PATH
cmake -S engine -B engine/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build engine/build
ctest --test-dir engine/build --output-on-failure
```

From PowerShell, put `C:\msys64\ucrt64\bin` first on `PATH` and run the same commands.
The executables need the DLLs in that folder at run time.

### Windows: Visual Studio + vcpkg

Needs Visual Studio 2022 (or Build Tools) with the C++ workload. `engine/vcpkg.json`
lists the dependencies, so vcpkg installs them on the first configure (building
OpenCascade from source takes a while):

```powershell
git clone https://github.com/microsoft/vcpkg C:\vcpkg
C:\vcpkg\bootstrap-vcpkg.bat
cmake -S engine -B engine/build -DCMAKE_TOOLCHAIN_FILE=C:/vcpkg/scripts/buildsystems/vcpkg.cmake
cmake --build engine/build --config Release
ctest --test-dir engine/build -C Release --output-on-failure
```

(This path has not been run yet. MSYS2 has; Ubuntu runs in CI.)

### Linux (Ubuntu 24.04)

```sh
sudo apt install cmake ninja-build g++ nlohmann-json3-dev libeigen3-dev doctest-dev \
  libocct-foundation-dev libocct-modeling-data-dev libocct-modeling-algorithms-dev \
  libocct-data-exchange-dev libocct-ocaf-dev libocct-visualization-dev libocct-draw-dev occt-misc
cmake -S engine -B engine/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build engine/build
ctest --test-dir engine/build --output-on-failure
```

OCCT's CMake config checks every toolkit, which is why all the `libocct-*-dev`
packages are listed. Works with OCCT 7.6 (Ubuntu) and 7.9 (MSYS2).

## CLI

```sh
cadengine model.cad.json [--step out.step] [--stl out.stl] [--mesh out.json] [--step-cache dir] [--motion name=from:to[:steps]]
```

Prints a JSON report on stdout:

```json
{
  "ok": true,
  "features": [
    {"id": "base", "type": "extrude", "name": "Base plate", "status": "ok", "ms": 2.1},
    {"id": "big", "type": "fillet", "name": "big", "status": "error",
     "message": "fillet r=12 failed on 4 edges ",
     "suggestion": "largest radius that works on these edges is about 9.9 mm", "ms": 41.0}
  ],
  "parameters": {"w": 60},
  "volume": 22264.765,
  "bbox": {"min": [-30, -20, 0], "max": [30, 20, 40]},
  "faces": 16, "solids": 1, "valid": true,
  "cache": {"rebuilt": 8, "reused": 0},
  "outputs": {"step": "out.step"},
  "timings": {"parse_ms": 0.3, "rebuild_ms": 60.4, "mates_ms": 1.2, "export_ms": 24.9, "total_ms": 178.7}
}
```

`mates_ms` measures the mate solve within the rebuild. Do not add it to `rebuild_ms` again.

A feature can also carry `"warning"` (it worked, but probably not as meant, e.g. a cut
that removes nothing). Exit code: `0` all features ok, `1` some feature failed (the body
is still built from the others), `2` the file could not be used (`{"ok": false, "error": ...}`).

The report lists `lint` findings with feature ID, rule, message and severity. Errors
indicate invalid expressions or sketches. Warnings flag fragile references, sketch
freedom or conflicting constraints. Suggestions flag generic names, large sketches,
possible pattern opportunities, repeated values and feature order. Repeated dimensions
can be coincidental. Heuristics never reject or modify the model. Rebuild failures
and invalid dependency order also appear through the normal build and parser errors.

`--mesh` writes `{"positions": [...], "normals": [...], "indices": [...], "faces":
[{"start", "count", "feature"}]}`: triangle index ranges per B-rep face plus the feature
that owns each face, so a viewer maps a click to a face and then to the feature to edit. An
assembly also gets `"parts": [{"id", "name", "face_start", "face_count", "frame"}]`: each part's
range in `faces` and its datum as placed (`frame` = 12 numbers: origin, then its x, y and z axes
in world coordinates), so a viewer can move parts on their own.

`--motion name=from:to[:steps]` (with `--mesh`) drives the shared parameter `name` (say the
angle of an `angle` mate, i.e. a hinge) from `from` to `to` in `steps` steps (default 12),
solves the mates at each, and adds `"motion": {"parameter", "values", "ok", "errors"?,
"frames": {part id: [frame per step]}}` to the mesh. Linkages follow (a strut between two arms
moves as the mates make it). Parts whose features do not use the parameter come from the cache,
so a step costs about one mate solve. A viewer plays the motion back by blending the frames: a
part at a step is moved by `frame(step) * frame(placed)^-1`. The phone viewer (`cad-viewer`)
uses it for its fold slider. Both endpoints are included, so 12 steps give 13 samples.
Inspect every `motion.ok` entry. This exports poses only. The [desktop validation sweep](../app/README.md#desktop-assembly-workflow)
takes a sample count and can also check specified clearances.

`--step-cache dir` also caches resolved CAD references before placement,
using the linked document contents, nested dependencies, chosen source part,
rollback and OpenCascade version. STEP dependencies use file size and modification
time. Keep the cache local. Delete it after changing modeling semantics or
replacing a STEP with a file that preserves both size and timestamp.

`--step-cache dir` keeps a binary copy of every STEP file it imports in `dir` (keyed by the
file's path, size and date), so the next import of the same file loads 4-5x faster. The app
uses `<cache folder>/step`; it keeps up to 128 recent entries and is safe to delete.

## The `.cad.json` format

```json
{
  "version": 1,
  "units": "mm",
  "parameters": {"w": 60, "half": "w/2"},
  "rollback": "base",
  "features": [
    {"id": "s1", "type": "sketch", "plane": "XY",
     "entities": [{"type": "rectangle", "width": "w", "height": 40, "r": 3}]},
    {"id": "base", "type": "extrude", "name": "Base plate", "sketch": "s1", "depth": 5}
  ]
}
```

- `version` must be 1; `units` must be `"mm"`.
- `id`: permanent and unique. Never renumber: other features and the app refer to it.
- `name` (optional): what the tree shows. `suppressed: true` skips a feature.
- `rollback` (optional): rebuild stops after this feature (like dragging SolidWorks'
  rollback bar). Later features are reported as `skipped`.
- A feature may only refer to features before it.
- Any number can be an expression string using parameters: `+ - * / ^`, parentheses,
  `pi`, `sqrt abs min max`, and `sin cos tan` in degrees. Parameters may use each other
  (`"half": "w/2"`); cycles and unknown names are errors.

### Planes

Used by `sketch` and `hole` as `"plane"`, with an optional `"offset"` (mm along the
normal) next to it. Z is up.

| plane | normal | sketch x | sketch y |
|---|---|---|---|
| `"XY"` / `"top"` | +Z | +X | +Y |
| `"XZ"` / `"front"` | -Y | +X | +Z |
| `"YZ"` / `"right"` | +X | +Y | +Z |
| `{"origin": [x,y,z], "normal": [x,y,z], "xdir": [x,y,z]}` | normal | xdir | normal × xdir |
| `{"face": selector}` | the face's outward normal | see below | |

On a face, the origin is the world origin projected onto the face's plane, so sketch
coordinates stay put when the face grows or shrinks. Sketch x is world +X on horizontal
faces; on other faces it is horizontal, pointing right when you look at the face (so the
front face behaves like `XZ`). Give `"xdir"` inside the plane object to override. The
selector must match exactly one flat face.

### Features

**`sketch`**: `plane`, `entities`. Closed loops only. Nesting decides holes: a loop
inside another is a hole, a loop inside that hole is solid again.

| entity | fields |
|---|---|
| `rectangle` | `width`, `height`, `center: [x,y]` (default 0,0) or `corner: [x,y]` (lower left), optional `r` (corner radius) |
| `circle` | `center` (default 0,0), `r` or `d` |
| `polygon` | `points: [[x,y], ...]` (closed automatically), optional `r` (rounds every corner) |
| `path` | `start: [x,y]`, `segments: [{"line": [x,y]}, {"arc": {"through": [x,y], "to": [x,y]}}]`, must end at `start`. A segment's `r` rounds the corner at its end with a tangent arc (the last segment's: the corner at `start`), between lines and arcs alike |
| `line` | `a: [x,y]`, `b: [x,y]`; construction/guide geometry, not a profile loop |

Any entity can also have `"construction": true` to keep it out of the solid profile. Entities may
have permanent short string IDs such as `"id": "e1"`. A sketch's optional `"relations"` array stores
geometric constraints as `{"type", "a", "b"}`. New references use `{"entity": "e1"}` or
`{"entity": "e1", "segment": 0}` so reordering entities does not change their meaning; legacy entity
indices and `{"entity": index, "segment": index}` remain readable. Segments select rectangle sides
(0–3) or straight path segments. Supported types are `parallel`, `perpendicular`, `collinear`,
`touch`/`tangent`, `equal`, and `symmetric` (which also has a line in `"guide"`). The second
entity moves to satisfy the relation against the first; circles can be tangent or equal, and
symmetry mirrors lines, circles, rectangles, polygons and paths. Relations are evaluated on
every rebuild and parameters/expressions still work in the untouched fields.

**Defined and free values.** Every number in a sketch is a dimension: typed on purpose, so the
sketch editor shows it as defined (black) and it does not drag. Only values in an entity's
`"free"` mark are undefined (blue, draggable): `"free": true` for all of its plain-number values, or
a list such as `["a", "width", "center", "points.2", "segments.0.line", "segments.1.arc.to"]`.
The editor marks geometry drawn by hand as free and removes a value from the mark when it is
given a dimension. Expressions are never free. The engine ignores `"free"` when it builds.

**`extrude`**: `sketch`, `depth` or `through_all: true`, `direction`
(`normal` | `reverse` | `both`), `op` (`new` | `add` | `cut`).
Defaults: `op` is `new` for the first solid, otherwise `add`. `add`/`new` go `normal`;
`cut` goes `reverse` (into the material); a `through_all` cut goes `both`. `both` with a
`depth` is symmetric (half each side).
End conditions: `end` = `blind` (default, `depth`), `up_to_next`, `up_to_vertex` (`vertex:
[x,y,z]` or a reference point), `up_to_surface` / `offset_from_surface` (`face`: a face
selector parallel to the sketch, plus `offset`). Options: `depth2` (direction 2, the other way
too), `draft` (degrees, while extruding), `thin` (a wall this thick around the profile instead
of the filled region).

**`revolve`**: `sketch`, `axis` (`"x"`, `"y"` = the sketch axes, or
`{"point": [x,y], "dir": [dx,dy]}` in sketch coordinates), `angle` (degrees, default
360), `op`.

**`fillet`**: `edges` (selector) or `faces` (all edges of those faces), `r`, optional `r2`
(variable radius: `r` at each edge's start, `r2` at its end). **`chamfer`**: `edges` or
`faces`, `d`, optional `d2` (distance-distance). One fillet may take several kinds of edges.
If it fails, the engine searches for the largest value that works and puts it in the suggestion.
`"full_round": face selector` instead of `edges`/`r` is SolidWorks' full round fillet: each picked
flat face (a tab's end) becomes a half-round exactly as wide as the face, between the closest
pair of parallel side faces next to it, running as far as those sides go. (A fillet of exactly
half the width fails in OpenCascade.)

**`shell`**: `faces` (selector: the faces to remove, i.e. the openings), `thickness`.
Walls grow inward, so the outside stays where it was.

**`hole`**: `plane` (usually `{"face": ...}`), `points: [[x,y], ...]` in that plane,
`size` (`"M2"` ... `"M12"`) with `kind` `clearance` (default) or `tap`, or `d` in mm;
`depth` or `through: true`. Holes go into the material (against the plane normal).
Counterbore (Hole Wizard): add `cbore_d` and `cbore_depth`.

| size | M2 | M2.5 | M3 | M4 | M5 | M6 | M8 | M10 | M12 |
|---|---|---|---|---|---|---|---|---|---|
| clearance (ISO 273 normal) | 2.4 | 2.9 | 3.4 | 4.5 | 5.5 | 6.6 | 9 | 11 | 13.5 |
| tap drill | 1.6 | 2.05 | 2.5 | 3.3 | 4.2 | 5.0 | 6.8 | 8.5 | 10.2 |

**`import`**: `file` (a `.step` / `.stp`), optional `at` (a move), `op`. Reads every solid of
the file through XCAF: faces keep the file's colors and, for an assembly, the component they
belong to (the first level under the root: `"<instance> · <part>"`, e.g. `"U3 · ESP32-S3"`).
Colors and components follow the faces through later features (`--mesh` lists them per face;
the `component` selector picks them). An import that starts its part keeps them; one added
onto an existing body (`op: add`) doesn't. Solids with voids (`BREP_WITH_VOIDS`) load as their
outer shell: OpenCascade 7.9 crashes on some of them. `source` is free for the app (the KiCad
board a STEP came from); the engine ignores it.

**Imported files** are part of the rebuild key: a `.cad.json` by its content, a STEP (or
other) file by its size and modification time, so a new export of the same file rebuilds the
import and everything after it.

**Reference import**: `file` may be another `.cad.json`. The engine rebuilds that model and
takes `source_part` (a part id; leave it out when the source has no parts): the part's own
solid, before its placement there, with its colors. It is read only here: edit it at its
source. The source file's content is part of the cache key, so a changed source rebuilds the
import and what follows; an error in the source is reported on the import. References may
nest (up to 8 deep). A relative `file` is read from the folder of the document that imports it
(`Document::baseDir`, set by `loadDocument` and by the app from the open file), so a folder of
models that reference each other can be moved. `source_rollback: "id"` takes the source as it is
after that feature; `mirror` (a plane like a sketch plane: `"YZ"`, `{"origin", "normal"}`) takes
its mirror image before `at`. Together they make a mirrored derived part that stays linked to its
source, as SolidWorks' Insert > Mirror Part.

**`linear_pattern`**, **`circular_pattern`**, **`mirror`** repeat the solids that earlier
features added or cut (`extrude`, `revolve`, `hole`, `import`, or another pattern / mirror),
with the same op: a pattern of a hole drills more holes, a pattern of a boss adds more
bosses. The originals stay. Which features: `features: ["h1", "boss"]` (or one id), or
`faces: selector` (the features that made those faces). Copies are owned by the pattern, so
`{"feature": "p1"}` selects them (to fillet them all, say). Fillets, chamfers and shells
can't be repeated: pattern what they round, then fillet the pattern.

- `linear_pattern`: `direction` (`"x"`, `"-y"`, `[dx, dy, dz]` or `{"edge": selector}`, a
  straight edge), `count` (with the original, >= 2), `spacing` (between neighbours) or
  `extent` (first to last). Optional second direction for a grid: `direction2`, `count2`,
  `spacing2` / `extent2`.
- `circular_pattern`: `axis` (`"z"` through the origin, `{"point": [x, y, z], "dir": "z"}`,
  `{"edge": selector}` (a circle edge's axis) or `{"face": selector}` (a cylinder's axis)),
  `count`, `angle` (default 360: spread evenly all around; less: the last copy is at `angle`).
- `mirror`: `plane` like a sketch plane (`"YZ"`, `{"origin", "normal"}`, `offset`), or
  `{"face": selector}` (a flat face: the copy lands on the other side of it).

```json
{"id": "p1", "type": "linear_pattern", "features": ["h1"], "direction": "x", "count": 4, "spacing": "pitch"}
{"id": "c1", "type": "circular_pattern", "features": ["rib"], "axis": {"face": {"feature": "hub", "type": "cylinder"}}, "count": 6}
{"id": "m1", "type": "mirror", "features": ["boss", "h2"], "plane": "YZ"}
```

Errors say what to do instead (e.g. a pattern of a fillet lists the features that can be
repeated).

**More features** (SolidWorks equivalents; `op` is `add` / `cut` / `new` where it applies):

| type | fields |
|---|---|
| `sweep` | `sketch` (profile), `path` (a sketch with an open contour, or a `sketch3d`), `twist` (degrees), `end_scale` |
| `sketch3d` | `points: [[x,y,z], ...]`, `corner_r`: a 3D polyline, used as a sweep path |
| `loft` | `sketches: [ids in order, 2 or more]` |
| `draft` | `faces` (to lean), `neutral` (the face that keeps its size; its normal is the pull), `angle`, `reverse` |
| `rib` | `sketch` (an open line or chain), `thickness`, `flip`: a wall from the line to the body |
| `wrap` | `sketch`, `face` (a cylinder), `depth`, `kind` (`emboss` / `deboss`), `method` (`unroll`, default, or `project`) |
| `thicken` | `faces`, `thickness`, `flip`, `op` (`add` / `cut`) |
| `knit` | `sketches`, `tolerance`: flat sketch regions sewn into a closed solid |
| `trim` | `plane` (as a sketch's), `offset`, `flip`: cut away the side the normal points to |
| `base_flange` | `sketch`, `thickness`, `bend_radius`: a sheet-metal plate |
| `edge_flange` | `edge` (straight, on the sheet), `length`, `thickness`, `radius`: bent up 90° |
| `flat_pattern` | `k_factor` (default 0.44): the sheet unfolded into its blank |
| `structural_member` | `sketch` (lines), `size`, `wall`, `corners` (`miter` / `overlap`): square tubes |
| `cavity` | `margin`, `shrink` (%), `parting_z`: mold core and cavity around the part |
| `move_body` | `rotate: {axis, angle, point}`, `translate: [x,y,z]` |
| `plane` | `plane` + `offset`; or `plane` + `axis` + `angle`; or `points` (three); also `midplane`, `normal_to` |
| `axis` | `axis` (`"z"`, `{point, dir}`, `{edge}`, `{face}`) or `points` (two) |
| `point` | `at: [x,y,z]`, or `edge` (its middle), or `face` (its center) |
| `coordinate_system` | `origin`, `x`, `z`; gives planes `<id>`, `<id>/xz`, `<id>/yz` and axes `<id>/x`, `/y`, `/z` |

Reference planes, axes and points are features: sketches, mirrors, patterns and extrudes refer
to them by id. A sketch's `"relations"` and dimensions are solved together (see *Defined and
free values* above).

**Configurations:** `configurations` (`{"Long": {"parameters": {...}, "suppressed": [...],
"unsuppressed": [...]}}`) with `configuration` picking the active one; its parameter values
and suppressions apply when the file is read. Other document-level keys are for the app and
ignored by the build: `material` (mass properties; densities in `kernel.h`), `appearance`,
`display_states` and `folders`.

### Assemblies (parts)

A document can hold several parts. List them in `"parts"` and give each feature a
`"part"` (features without one belong to the first part):

```json
"parts": [
  {"id": "box", "name": "Box"},
  {"id": "lid", "name": "Lid", "at": [0, 0, "h + 15"], "rotate": {"axis": "z", "angle": 90}}
],
"features": [
  {"id": "s1", "type": "sketch", "plane": "XY", "entities": [...]},
  {"id": "lid_plate", "type": "extrude", "part": "lid", "sketch": "s2", "depth": 3}, ...
]
```

- Each part builds its own solid from its own features, in document order, with its own
  cache chain: selectors, `op: "new"`, patterns only see that part. A feature can only refer
  to features of its own part (checked when the file is read).
- Then each part is placed: `rotate` (about its own origin; `axis` `"x"`/`"y"`/`"z"` or
  `[x, y, z]`, `angle` in degrees) and then `at` (a move). Both take expressions. Moving a part
  rebuilds nothing; a bad placement is reported on the part (`parts[].error`).
- The result is a compound of the placed parts; every face still knows its feature. The CLI
  report lists `parts` with volume and face count. Parts don't cut or join each other.
- A document without `"parts"` is a single part, exactly as before.
- **Skeleton.** One part may be `{"id": "skel", "name": "Skeleton", "skeleton": true}`: it
  holds only sketches (key interfaces and the envelope: PCB outline, window, gasket line) and
  makes no solid. Every part may build on its sketches (`{"type": "extrude", "part": "case",
  "sketch": "pcb_outline", ...}`); parts never refer to each other. A skeleton change rebuilds
  exactly the steps that use it. Its features need `"part"` like any other part's.
- **Sub-assemblies.** `{"id": "bezel", "in": "display", "at": [...]}` puts a part in another:
  its placement is applied first, then the parent's (and so on up), so moving the parent moves
  everything in it. A parent may have no features (a pure group). `parts[].in` in the report.
- **Part parameters.** A part may have its own `"parameters"` (`{"id": "bezel", "parameters":
  {"wall_t": 1.5, "inner": "case_w - 2 * wall_t"}}`): its features and placement see them next to
  the document's shared parameters (which they may use); a name can't be both. Doc op:
  `{"op": "param", "part": "bezel", "name": "wall_t", "value": 2}`. `parameterUsers(doc)` tells
  which parts each shared parameter affects.
- **Revisions.** A part may carry `"rev": "C"` and `"rev_key"` (its geometry key when rev C
  was released). The report marks `"modified": true` when the geometry changed since (moving a
  part is not a change). `releaseParts(parts, result)` gives every new or changed part the next
  letter (A, B, ... Z, AA); the app's Release parts uses it, and part exports are named
  `Bezel_revD.step`. Git stays the history; revisions are labels on top.
- **Instances.** `{"id": "screw_2", "name": "Screw 2", "instance_of": "screw_1", "at": [...]}` is
  a copy of another part: no features of its own, the same solid built once, its own placement
  (and the same display mesh, since placing shares the geometry). Change it by changing the
  part it copies. Not an instance of an instance, and not the first part.
- **Datums.** Every part has its own datum: the origin, planes `XY` / `XZ` / `YZ` and axes
  `x` / `y` / `z` it was built in, carried by its placement (and its mates). The world datum
  never moves. `parts[].frame` is where a part's datum ended up (the CLI report prints it too, as `origin`, `x`, `y`, `z`).
- **Mates** (`src/mates.cpp`), solved together as in SolidWorks. A part may have `"mates":
  [{"type", "face": what on this part, "to": {"part": id | "world", "face": what}, ...}]`. *what*
  is a face selector (a flat face is a plane, a round face its axis), `{"edge": selector}` (a
  straight edge, or a circle's axis), or a datum name (`"origin"`, `"XY"`, `"x"`, ...), picked in
  the part's own coordinates (like its features: `near` points too), so it holds wherever the
  part moves. Types:
  `coincident`, `distance` (`distance`; along the target plane's normal, `"flip": true` for
  behind it), `concentric`, `parallel`, `perpendicular`, `angle` (`angle`, 0–180; with `"about":
  an axis of the other part` it is signed, -360–360, and says which way to turn), `lock`
  (moves exactly with the other part), `limit_distance` / `limit_angle` (`min`, `max`; never take
  a degree of freedom away), and `hinge` (`face`/`to`: round faces, optional `"planes": {"face",
  "to"}` coincident, optional `"limits": {"face", "to", "min", "max"}` signed about the hinge).
  `"align": "aligned" | "anti_aligned"` fixes which way two planes or axes face (default: as
  placed). A part is fixed where `at` / `rotate` put it unless it has mates (or `"fixed":
  false`); mated parts move by the smallest motion from where they were placed, so what the
  mates leave free stays as placed. A part in a sub-assembly without mates of its own moves with
  its parent. The report gives each mated part `dof` and `motion` ("fully defined", "turns about
  [0, 1, 0]", "2 degrees of freedom left") and lists every mate with `ok`. Mates that cannot all
  hold are an error on the parts ("mates conflict (over-defined) ... cannot all hold") and
  nothing moves. `Engine::dragParts` is a mouse drag on a rebuilt assembly: the grabbed point is
  pulled onto the mouse's ray while the mates keep holding, so only what they leave free moves
  (fully defined and fixed parts stay; a part without mates that nothing is mated to is free).
- Doc op: `{"op": "parts", "value": [...]}` sets the list (a part still used by features
  can't be removed). Move a feature with `{"op": "set", "id", "path": "part", "value": "lid"}`.

### Selectors

A selector is an object; all its keys must match. An array of selectors is a union.

| key | faces | edges |
|---|---|---|
| `feature: "id"` | made by that feature | touching a face made by that feature |
| `meets: "id"` (with `feature`) | – | only where that feature's faces meet faces of `id` (or a list of ids, or `"other"`: any other feature): a boss's base edges are `{"feature": "boss", "meets": "base"}` |
| `on: face selector` | – | only edges bordering a face it picks: a slot's corners on the flat flank, not on the round beside it, are `{"feature": "slot", "on": {"feature": "body", "type": "plane"}}`. Prefer it to `near`: it follows the model when dimensions change |
| `type` | `plane` `cylinder` `cone` `sphere` `torus` | `line` `circle` |
| `normal: "+z"` | flat faces facing that way | – |
| `parallel: "x"` | – | straight edges along that axis |
| `axis: "z"` | cylinders/cones around that axis | circles around that axis |
| `radius: 3` | cylinders with that radius | circles with that radius |
| `at: "+z"` | the extreme ones along that direction (by centroid) | the extreme ones (by midpoint) |
| `near: [[x,y,z], ...]` | nearest face to each point (exact distance) | nearest edge to each point (exact distance) |
| `tol: 0.5` | maximum `near` distance in mm (default 0.5) | same |
| `exclude: selector` | subtract a selector object or array | same |
| `all: true` | everything | everything |
| `component: "J1"` | of that imported component (a STEP assembly's first-level part, e.g. a KiCad footprint by reference: `"J1"` matches `"J1 · USB_C"`) | – |
| `ids: [0, 3]` | raw indices (discouraged: they change when the model does) | same |

`at` and `exclude` are applied after the other keys: `{"feature": "boss", "type":
"circle", "at": "+z"}` is the top rim of the boss even if the boss is not the highest
thing in the model. Seam edges of round faces are never selected (except by `ids`).
Each `near` point selects one nearest item. Outside an exclusion, a point farther than `tol` is an
error naming the point, nearest distance and tolerance; its suggested fix explicitly asks to use
the different nearest item. Inside `exclude`, a stale point instead warns with its nearest distance
and is ignored, without a fix, so other exclusions and the feature still work. An exact-distance tie
chooses the lower index and warns. An exclusion that removes nothing warns, and one that removes
everything is an error.

If a selector matches nothing, the error lists what exists, e.g. `12 edges: 4x line
parallel x; 4x line parallel y; 4x line parallel z`.

Examples:
- top edges of the base: `{"feature": "base", "at": "+z"}`
- vertical edges: `{"parallel": "z"}`
- the top face: `{"normal": "+z", "at": "+z"}`
- the bore of a hole: `{"feature": "h1", "type": "cylinder"}`
- one clicked top edge: `{"feature": "base", "at": "+z", "near": [[0, -20, 10]]}`
- three of the four top edges, keeping the geometric rule:
  `[{"feature": "base", "at": "+z", "exclude": {"near": [[0, -20, 10]]}}]`
- a rule plus one manually added edge (the canonical clicked-edit union):
  `[{"feature": "base", "at": "+z", "exclude": {"near": [[0, -20, 10]]}}, {"near": [[30, 0, 0]]}]`

`near` points are absolute world coordinates, rounded to 0.001 mm by clicked edits. They do not
move when an upstream sketch changes. The original rule still does most of the work. A stale manual
addition reports the nearest current midpoint and asks before using that different edge. A stale
exclusion is only a warning and is never moved automatically. This keeps manual additions and
exclusions visible instead of silently changing which edges are rounded.

### Elastic properties of assembly parts

A part can store a material and its in-plane elastic properties independently of
the geometry. For example, the following part uses illustrative carbon values.

```json
{"id":"strip", "material":"Carbon fiber (quasi-isotropic)",
 "elastic":{"youngMPa":50000, "poisson":0.30}}
```

Density comes from the shared materials table. The desktop plate preview uses
the per-part modulus and Poisson ratio. It keeps the mesh, current deformation,
contact choices and grip state outside the document. See
[Live plate FEA](../app/README.md#live-plate-fea) for assumptions and limitations.

### Coupled impact studies

The desktop app reads `design.fea` and supplies the assembled mesh to the transient
solver. See [the fixture](../app/tests/impact.cad.json) and
[setup and limits](../app/README.md#coupled-3d-impact-preview). The parameter
flex test below checks design variants. It does not calculate stress or impact.

## How rebuilds work

1. Parameters are evaluated.
2. Each feature's cache key = hash(previous key + the feature's JSON + values of the
   parameters it uses). If the key is in the cache, the stored result is reused.
3. A failed feature keeps the previous body and records the error; later features still
   run. Features that refer to a failed (or suppressed) feature fail with
   `depends on <id>, which failed`.
4. Every boolean, fillet, chamfer and shell reports, for each new face, which old face
   it came from (OCCT history, or geometry for shell). New faces belong to the feature
   that made them; that is the face→feature map.
5. Warnings: an `add` that leaves a separate body, a cut that removes nothing.

### Flex test

Automatic flex changes each independent numeric driver separately. Use `design.parameters`
to specify endpoints, mark whole numbers or exclude fixed interfaces. Otherwise a nonzero
value gets ±20% and an integer gets ±1 (direct pattern counts have a lower limit of 2).
Repeated `--flex-range name=low:high` arguments explicitly select drivers and override
automatic exclusions. Qualify part-local names as `part.name`. The nominal case and the
two endpoints report failures, measured checks and new or increased part overlap in mm³.
An existing nominal failure also fails the report. An empty case list means no variation
was tested. A flex run does not change the document.

### Design metadata and measurements

Version 1 files can include an optional `design` object, editable with the `meta` operation
using key `design`. Merge existing settings first. The engine still takes geometry values
from `parameters` and feature definitions. For example, a document with a numeric `pitch`,
a derived `half_pitch`, a fixed `bolt_d` and a feature named by ID `bolts` could include

```json
{
  "design": {
    "parameters": {
      "pitch": {"label": "Motor bolt spacing", "unit": "mm", "range": [40, 50]},
      "bolt_d": {"fixed": true},
      "half_pitch": {"show": false}
    },
    "checks": [
      {"feature": "bolts", "measure": "pitch", "equals": "pitch"},
      {"feature": "bolts", "measure": "center_x", "equals": 0}
    ]
  }
}
```

`show` defaults to true for numbers and false for formulas. `integer` requests whole
flex values. `fixed` only excludes automatic variations. Bounds are test cases, not input
limits. Check targets (`equals`, `min`, `max`) and `tolerance` (default 0.001) can be
expressions in the feature's parameter scope. Measurements use final placed geometry.

- `width`, `depth`, `height` measure world X, Y, Z extents of the owning part.
  `solids` and `volume` measure that entire part too.
- `cylinders` counts surviving cylindrical faces owned by the feature. `diameter`
  requires uniform radii. `pitch` requires exactly two parallel cylinder axes.
  `center_x` and `center_y` average the axis positions of Z-aligned cylinders.
- A missing feature, unsupported measure or ambiguous diameter or pitch fails the check.
  Split faces and later features can change ownership. Passing these checks does not
  establish through depth, wall clearance, manufacturability or fit under all conditions.

See [motor mount](examples/motor_mount.cad.json), [bearing housing](examples/bearing_housing.cad.json)
and [ribbed support](examples/ribbed_support.cad.json). Regression tests also use the
existing bracket, enclosure and box-and-lid assembly without converting them.

### Parallel parts

Parts don't depend on each other, so `Engine::setParallel(makeKernel, threads)` builds them at
the same time, one kernel per thread (the CLI: `--threads n`, default up to 4; the app uses up
to 4). Results are the same as one after the other. OpenCascade's fillets, chamfers and shells
and its STEP reader/writer are not safe on several threads at once, so those run one at a time.
Dive computer case, warm STEP cache: 10.2 s → 7.3 s.

## Code map

| file | what |
|---|---|
| `src/model.*` | `.cad.json` parsing and checks, parameters |
| `src/expr.*` | expression evaluator |
| `src/kernel.h` | the kernel interface (kernel-neutral types) |
| `src/occt_kernel.cpp` | OpenCascade implementation (the only OCCT user) |
| `src/features.*` | sketch planes, entities, the features |
| `src/selectors.*` | selector rules |
| `src/engine.*` | rebuild loop, cache, statuses |
| `src/referencecache.h` | cache keys for linked geometry |
| `src/mates.cpp`, `src/poses.*` | assembly solve and CLI motion sampling |
| `src/platefea.*`, `src/plateassembly.*` | single-plate mechanics and assembly contact |
| `src/transient.*` | experimental 3D transient solver |
| `src/sketchrelations.*`, `src/sketchanalysis.*` | sketch relations, the solver (Eigen), definition status (DOF) |
| `src/lint.*` | model lint (modeling-practice hints) |
| `src/flex.*` | flex test (parameters to their ends, failures and overlaps) |
| `src/main.cpp` | CLI |
| `tests/` | doctest suite (`ctest`) |
| `examples/` | `bracket` (M3 holes, fillets), `knob` (revolve), `enclosure` (shell), `flange` (circular pattern, mirror), `box_and_lid` (two parts), `skeleton_case` (skeleton part), `display_module` (sub-assembly), `part_parameters` (part parameters), `standoffs` (instances) |

## Known limits (v1)

- One body per part. `op: "new"` only starts it; the next solid must `add` or `cut`. Parts
  are placed (and mated); they never cut or join each other.
- Sketch loops must not cross each other.
- Selectors look at geometry rules only; there is no "this exact edge, tracked through
  edits" naming yet (a pick that no longer resolves is reported as a missing reference).
- Not planned: sweep guide curves, trim by a curved surface, gravity / springs in Motion Study;
  a flat pattern ignores cuts made after the flanges.
- The in-memory step cache is separate from the optional on-disk reference cache.
- Not thread-safe: one `Engine` and one `Kernel` per thread.
