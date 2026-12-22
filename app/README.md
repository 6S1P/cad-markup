# CAD Markup desktop app

A standalone Windows CAD app where you mark up a part and Codex or Claude builds it, or you model it
by hand with SolidWorks-style tools. The screen is the model with a command bar, markup
tools, a numbered feature tree, and a provider chat. Both ways write the same parametric
feature tree, so the assistant can edit what you modeled and the other way round. The parametric
engine (`engine/`, OpenCascade) does the building in the background.

![CAD Markup: a bracket with numbered marks, the feature tree and the chat](screenshot.png)

See the [agent handoff](../docs/HANDOFF.md) for a complete Desktop iteration.

Ways to start
- **Import** a model (Import button, Ctrl+I, or drop a file on the window). A STEP file
  becomes an `import` feature: the start of the solid, which the agent can build on. An STL
  is a reference mesh: you can mark it up, but it isn't edited. A STEP file is first loaded
  by `cadengine.exe` in a separate process: one that crashes OpenCascade (or takes over 5
  minutes) is refused with a message instead of closing the app, and an import in a saved
  file or recovered work that would crash is suppressed. STEP colors and assembly names come
  along: faces show in the file's colors, and hovering a component shows its name
  ("U3 · ESP32-S3-MINI-1") as a tooltip and in the line under the view.
- **KiCad boards** (`.kicad_pcb`): drop one on the window or import it (see below).
- **Describe** a new part to the assistant in the chat, or start from a simple plate.

## KiCad boards

Drop a `.kicad_pcb` on the window, use Import / Open, start the app with one
(`cadmarkup board.kicad_pcb`), or ask the assistant ("bring in the main board", `cad_open` with the
path). Each board becomes its **own part**, named after the file and placed at KiCad's own
coordinates (boards laid out to line up in KiCad line up here too), in KiCad's colors with tracks, pads and silkscreen, so you and the assistant can design an
enclosure, bracket or panel around it. Several boards make an assembly; move them with
right-click → *Move or turn…*.

- **How:** KiCad's own `kicad-cli pcb export step` runs in the background (`--subst-models
  --include-tracks --include-pads --include-silkscreen`, whichever of those your KiCad has),
  then the STEP is checked in the helper process and imported. The import feature keeps the
  board as `"source"`.
- **KiCad 8 or newer** is needed. kicad-cli is found via the `KICAD_CLI` environment variable,
  `PATH`, then `Program Files\KiCad\<version>\bin` and `%LOCALAPPDATA%\Programs\KiCad\<version>\bin`
  (newest first). Without it the app says what to install and where it looked.
- **Cache:** exports are kept per board and modification date in the app's cache folder
  (`<CAD_MARKUP_PROFILE>/cache/kicad` for test instances), so an unchanged board opens
  without KiCad. A model saved with boards keeps working on another PC (the board path is
  only used where it exists).
- **Live link:** the app watches each board. Save it in KiCad and the part updates in place a
  few seconds later (same placement, one undoable edit, "Updated MainBoard from KiCad" in the
  status line). Opening a model re-exports boards that changed since. Right-click a part →
  **Refresh from KiCad** does it by hand.
- **For agents:** `cad_select {"component": "J1"}` lists a footprint's faces with their bounding
  box, so openings, standoffs and clearances come from real positions; the playbook
  (`ai/modeling-playbook.md`, "KiCad boards") has the rules.
- Big boards take a while the first time (a 1,200-part board: ~30 s in KiCad, ~45 s to check
  and load); after that ~15–25 s from the cache.

## The AI: the app is a relay (no API key)
The app doesn't call a model API. It serves its engine as MCP tools on
`http://127.0.0.1:<port>/mcp`. It selects an available port from 4330–4339 and writes the
port, PID and private token to `~/.cad-markup/desktop.json` in the default profile.
Choose **Provider**, **Model** and **Effort** above the conversation. For example,
pick **Codex → GPT-6.3-Astra → High** if your installation offers it. Settings
apply to the next turn. You can change them when the chat is idle.

- **Start** with **+** or type in an empty sidebar. Send the first message to
  start a saved provider chat. **+ → New chat in a folder…** sets its working
  directory. Markup remembers session IDs, folders, names and settings.
- **Resume** with the folder button next to the chat title. Choose Codex or
  Claude Code and filter by title, folder or model. The picker shows each
  chat's last reported model and effort. A dash means the provider omitted
  the effort. The sidebar loads the available saved dialogue, including earlier
  turns and long messages. The provider
  resumes the original thread with its own history. Opening a chat leaves
  the current CAD part in place. Markup checks for new Codex messages when
  you switch back to the window or select the chat.
- **Steer an active Codex turn.** When Markup is running the turn, press
  **Enter** or click **Send** to give Codex more direction as it works.
  **Shift+Enter** adds a line. To queue by default, uncheck **⋯ → Steer
  active Codex turns with Enter**.
- **Queue a follow-up.** Press **Ctrl+Enter** to wait for the current turn
  to finish. Claude and chats owned by Codex Desktop always queue follow-ups.
  Each message keeps its marks, images and selection. Markup sends locally
  queued messages in order with an updated model summary. Click **Queued · Cancel**
  to remove one. Stop, a failed turn, opening another model or closing Markup
  clears the local queue. If you see **Delivery unconfirmed**, check the chat
  before resending. Markup will not retry that message automatically.
- **Keep Codex Desktop open.** If Codex already owns the chat, Markup queues
  the message and any markup images on that same thread. The status line shows
  when Codex picks it up. The open Codex session controls the model, effort
  and permissions. Approve any requested actions there. Stop in Markup
  tries to remove a pending message. Stop a running shared turn in Codex.
  If delivery is uncertain, check the Codex queue before sending again.
  Sharing requires a Codex version with the native thread queue.
- **Continue outside Markup** in the same local profile. The **⋯** menu
  provides a PowerShell resume command. Let Markup finish a local turn before
  opening it in a second app.
  Older temporary GPT turns have no saved thread to recover. The Claude
  picker reads local Claude Code sessions only. Web-only chats won't appear.
- **Switch providers** after a reply to use a different assistant on this part.
  Each provider saves a separate thread. During this app run, the next provider
  receives recent text exchanged in Markup with the other provider (up to
  48,000 characters). Earlier images aren't replayed. Use **+** to start fresh.

**Codex** uses the Windows desktop app's bundled CLI or a CLI on PATH.
Sign in with ChatGPT. Markup reads the local Codex model catalog and its
supported effort levels. Markup's local Codex process runs with a read-only
shell and can edit the open part through CAD tools. A shared Desktop turn
can use Markup's `--cad-call` client to call those tools under Desktop's
permissions. This client checks the original window's process ID and reads
the relay token locally. No token is sent in the chat.

**Claude Code** uses your local login. Choose Opus, Sonnet, Haiku, Default
or Auto. Auto plans new parts on the default model at high effort and edits
on Sonnet at low effort. The CLI loads the CAD tools alongside its built-in
tools. Actions that need permission show an **Allow / Always allow / Deny**
card. **⋯ → Auto-approve everything** turns off those cards.

While Claude works, the status line shows the current feature and elapsed
time. After the turn it shows timing and tool counts. Markup also records
model and timing metrics in `turns.log` next to `updates.log`.

**Connected sessions** can join through the CAD Markup MCP server
(`server.mjs`). Say *"listen to the CAD app"* in that session to bring it
into the sidebar. Connected sessions manage their own settings.
The bridge displays reported values, or **External** for unknown ones. You
can supply labels with `CAD_MARKUP_PROVIDER`, `CAD_MARKUP_MODEL` and
`CAD_MARKUP_EFFORT` in the bridge environment.

Tools: `cad_listen`, `cad_reply` (chat), `cad_read` (summary / document / feature /
playbook), `cad_edit` (document operations; rebuilds and returns errors), `cad_select`
(test a selector), `cad_view` (image of the 3D view), `cad_flex` (flex test: parameters to
their ends, what breaks or collides), `cad_export_step`, `cad_save` / `cad_open` and
`cad_read what=saved` (saved models). Use `cad_status`, `cad_stage`, `cad_validate` and
`cad_publish` for [checked switches](#desktop-assembly-workflow). `cad_open_bambu` hands
off one part for [manual slicing](#open-in-bambu-studio).

**Saved models:** say "save this as dive computer case" and the assistant saves it by name (with a
note on where it came from) to `Documents\CAD Markup\`. Any later chat can list them and open
one: "pull up the dive computer case". Nothing is saved unless you ask.

A `cad_edit` operation goes through the same undo stack as yours, grouped per message. The chat
shows a change card (click a line to select it, ↶ to undo just that line), changed
features get a badge in the tree, and the view flashes added (green) / changed (blue)
faces, plus a red ghost where material was removed.

The modeling rules the AI follows are in `ai/modeling-playbook.md` (also meant to ship
as a skill and in the MCP server later).

## Use
- **Markup** (tool rail left of the view, shortcuts in brackets): select [V], pin [P],
  draw [D], arrow [A] (drag for a direction, click for an arrow at the surface), measure
  [M], erase [E]; Esc cancels. The four colors [1–4] say what a mark means: change, add,
  remove, note. Every mark gets a number on the model and a row in the chat box with its
  own note field. Send sends your text, each mark (type, intent, note, coordinates in mm,
  the numbered feature under it) and a screenshot of the view with the numbers on it.
- **Editing marks:** drag a mark's number badge to move it (it re-attaches to the surface
  under it; a measurement's end dots move one end). Ctrl+Z while a markup tool is on takes
  back the mark being drawn, then the last mark, before it undoes model edits. Click a mark's
  row in the chat box to zoom to it. In a message you sent, click a mark's row (or the
  screenshot) to show that message's marks on the model again, paler; Esc hides them.
- **Sketchbook:** a blank 2D sheet in mm for an idea that has no model yet (*Sketch an idea*
  on the start screen, Edit → New sketch sheet (Ctrl+Shift+K), or right-click the tree). Tools:
  select [V], line [L] (keeps going until Esc or right-click), rectangle [R], circle [C], arc [A]
  (center, start, end), dimension [D] (two points, then where the line goes) and note [T]. Points
  snap to ends and centers, then to the grid (hold Shift to place freely); wheel zooms, right- or
  middle-drag pans, F fits. Double-click a dimension to type the value you mean ("45"), Delete
  removes the selected entity, Ctrl+Z undoes. Sheets are in the tree as S1, S2 ... and saved in
  the file. A sheet that changed goes with your next message: its entities in mm and an image,
  as design intent for the assistant. The cube button goes back to the model.
- **Assemblies:** a file can hold several parts (box and lid). Each part is a row (P1, P2)
  in the tree with its own features under it; click a part row to highlight it. Right-click:
  *New part*, *Move or turn…* (X/Y/Z and a rotation), rename, delete (when empty); on a
  feature, *Move to part…* moves it with the features tied to it. Hovering a part in the 3D
  view lights up its row; right-click a part (in the view or the tree) to *Hide* it, *Make
  transparent* or *Show all parts*. Undo and Redo restore visibility without rebuilding
  the model or marking it dirty. Switching documents resets this history. The agent can
  build and place parts too (see [the engine guide](../engine/README.md)).
- **Big assemblies:** the tree follows the assembly structure. Sub-assemblies (`in`) nest, copies
  of a part fold under one row ("Bushing Hinge ×16", click it to select them all), and each
  level has a *Mates* folder. An imported part (another .cad.json) opens to show its own
  feature tree; double-click a row of it or right-click → *Open part* to edit it, and the
  breadcrumb's *‹ Back to …* returns to the assembly. Double-click a part, sub-assembly or
  copies row (or right-click → *Open in tree*) to show only what is in it, under a breadcrumb;
  the 3D view does not change (use *Isolate* for that, which also works on a sub-assembly or a
  copies group). Right-click parts → *New sub-assembly from these parts…* groups them in place.
  Selecting a part in the view opens its row. The model summary includes the tree scope.
  Clicking a sub-assembly, copies group or folder lights up everything in it on the model.
  *Isolate* also trims the tree to the isolated parts, with *Exit isolation* on top.
- **Assembly tab:** *Insert Component* (a .cad.json or STEP file as a new part), *New
  Sub-assembly*, *Mate*, *Move with Triad*, *Motion Study*, *Display States*, *Exploded View*,
  *Isolate* and *Interference Detection*. **Drag a part** with the left button to move it as
  its mates allow (a part on a hinge swivels about it; a part without mates that nothing is
  mated to moves freely; a fixed or fully defined part stays). Parts mated to it follow. A drag
  is shown only, not saved: the next rebuild puts everything back where the file says.
- **Feature links:** "#3" or "feature #3" in an assistant reply is a link: click it to select
  that feature in the tree and on the model ("pin #1", "mark #2" stay plain: those are marks).
- **Signing in:** if Claude Code isn't signed in (or the sign-in expired), the chat shows a
  *Sign in* card. It runs `claude auth login`, which opens the browser; paste the code into
  the card if the page shows one. The message is sent again once you're in. No terminal.
- Mouse (like SolidWorks): the left button only selects, it never turns the view. Click
  picks an edge when close to one, else the face (its feature is selected and revealed in the tree,
  expanding collapsed parts/folders as needed);
  Ctrl/Shift+click adds or removes; double-click a face for its owner's dimensions;
  Alt+double-click selects the whole part/body for moving, hiding or transparency.
  Middle-drag rotates about the point under the cursor, Ctrl+middle or right-drag pans,
  wheel zooms at the cursor. Choose Iso, Front, Top or Right beside the lower-left XYZ
  triad, or use Ctrl+1–8 for standard views. The buttons hide while sketching on a
  fixed plane. F fits the model and X toggles X-ray. Find Section and Edges in View.
- **Folders:** parts start collapsed when a file opens; click a part or folder chevron to open or
  fold it. Click a folder label to highlight all its features, including nested folders. Right-click
  features → *Move to folder…* ("Bezel/Boss ears" nests); right-click a folder to rename, remove,
  suppress or unsuppress everything in it and its nested folders (one undo step). A folder is a
  feature's `"folder"` field: it never changes the build order. The assistant can use folders too.
- In the tree, F2 renames a feature and dragging reorders it when dependencies allow.
  Right-click for editing, dependencies, suppression, rollback and deletion.
  Errors show the engine's suggestion with an *Apply* button;
  **Ask AI to fix** requests a repair that preserves the values you entered.
- File: New / Open / Save / Save As / recent files, Export STEP. Autosave every 30 s;
  after a crash the app offers to recover.

## Open in Bambu Studio

Right-click a part in the assembly tree or the 3D view and choose **Open in
Bambu Studio**. **File → Open in Bambu Studio** uses the selected part or the
current standalone solid. You can also ask the agent to open a named part.
The tool is `cad_open_bambu` with an optional exact `part` ID.

Markup creates a separate temporary STL in millimetres from the current
rebuilt geometry in part coordinates. Saved changes are not required. Each
handoff requires one valid solid and creates a new snapshot. Successful exports
remain under the OS temporary directory in `CADMarkup-Bambu-*` so Studio can
read them asynchronously. Bambu Studio receives only the file. Choose
orientation, settings, slicing and printing there. Launch success does not
confirm Studio has finished importing. Set `CAD_MARKUP_BAMBU_STUDIO` to the
absolute executable path for a custom install.

## Desktop assembly workflow

The default ribbon opens on Markup. Assembly has motion, exploded view,
isolation and interference. Evaluate has Measure, Section, X-ray, Live FEA,
Mass Properties and What's Wrong. **View → Show all modeling tools** restores
the full ribbon. Sketch controls appear during sketch editing. The filename
token R23 appears at the start of the title. Saving iterations does not advance it.

After a successful agent edit or revision switch, Markup remembers the editing
session per file in local settings. Reopening the file selects that chat if
available. An active turn or unsent draft takes precedence. A standalone Desktop
editor should supply its own thread ID on stage or edit. An anonymous bridge
cannot recover a Desktop conversation by filename. Markup reads provider
history locally on return and refreshes an ongoing Codex turn while active.
It can preview embedded Codex and Claude images and a local PNG, JPEG or WebP referenced
in a Markdown image within the thread folder. No extra inference is requested
for display. Sending marks still transmits the associated images. Very long
histories can take time to load. Large assemblies send a shorter context.

Use the authenticated CAD tools from Desktop. Start with `cad_status`.
Write an iteration under a separate path, keeping all the current links
intact. Send `cad_stage` with the candidate path, the current file as
`base`, its `version` and, when needed, `threadId`. Wait once using
`cad_validate` with the returned job. The candidate builds on another
worker. Markup checks geometry, mates, measured design checks and the
configured validation below. On success it switches in the same window
without fitting the camera, retaining visibility, isolation and selections
where IDs survive. Opening a revision resets document undo. An edit, an
active study, unsent marks or changed inputs hold the switch. Use
`publish:false` to review a prepared build, then `cad_publish` with its job.
Restage after a change. Jobs belong to their original relay session.
The ordinary Open command still opens files directly.

For example, put this inside `design` for a rigid assembly with a numeric
driver named fold and two parts named arm and case.

```json
{
  "requirements": ["Preserve the mounting pattern"],
  "validation": {
    "clearances": [{"a": "arm", "b": "case", "min": 1}],
    "sweep": {"parameter": "fold", "from": 0, "to": 90, "samples": 31}
  }
}
```

The sweep checks sampled placements with exact distances for listed pairs.
Use **Assembly → Motion Study** after publishing to replay the saved frames.
Descriptive requirements are notes. Only explicit checks are evaluated.
External project scripts, arbitrary gauges, unlisted collisions and motion
between samples are outside this check. Running the same sweep again requires
staging. The app never executes scripts embedded in a CAD file.

## Modeling by hand (SolidWorks-style)

The layout and workflow follow SolidWorks conventions (the icons are our own). Everything made
by hand is ordinary features in the `.cad.json`, so it saves, undoes and goes to the assistant like
any other edit. The plan and the full item list are in `docs/MANUAL_MODELING_PLAN.md` and
`docs/SOLIDWORKS_GAPS.md`.

- **Command bar** above the view, with four tabs:
  - **Features:** Extruded / Revolved / Swept / Lofted Boss/Base, Extruded / Revolved Cut, Hole
    (simple or counterbore), Fillet, Chamfer, Shell, Rib, Wrap, Thicken, Draft, sheet metal
    (Base Flange, Edge Flange, Flat Pattern), Knit Surface, Trim, Structural Member, Mold
    Cavity, Linear / Circular Pattern, Mirror, Reference Geometry (planes, axes, points,
    coordinate systems), and the assembly tools: Mate (coincident, concentric, distance, angle,
    parallel, perpendicular), Move with Triad, Motion Study, Display States, Exploded View.
  - **Sketch** creates a new profile on a selected flat face or plane (click a blue XY / XZ / YZ
    plane in the view to select it). With nothing selected, click Sketch, then the plane or
    face to sketch on (the planes light up orange under the mouse; Esc cancels). Extruded /
    Revolved Boss or Cut with no sketch selected works the same way: click a sketch in the
    tree to use it, or a plane / face to draw a new profile, which the feature continues with
    once you exit the sketch. Select an existing feature in the tree
    for **Edit Sketch** or **Edit Feature** when available. The active drawing tool
    stays highlighted. Press Esc to back out, ✓ to keep the sketch, or ✕ to discard it.
    Choose **Extrude** in the Sketch tab to preview a boss directly. Tools include Smart
    Dimension, 3D Sketch, Line (chained), Centerline, Rectangle, Circle, Arc (3-point,
    tangent), Slot, Polygon, Point, Trim / Extend / Convert / Offset / Mirror Entities, sketch
    fillet and chamfer, For Construction, Exit Sketch.
  - **Evaluate:** Measure (XYZ deltas, min distance, face area / perimeter), Section View,
    X-ray, Appearance (colors and textures), Mass Properties, Section Properties, Draft /
    Thickness / Undercut Analysis, Interference Detection, Make Drawing, Configurations,
    Equations, Pack and Go, Customize Keys, What's Wrong, Check Model (lint), Flex Test.
  - **Markup:** the pins, strokes, arrows and erase for talking to the assistant.
- **PropertyManager:** while a command or an edit runs, the left panel shows its options full
  height (collapsible groups), with ✓ / ✗ in its header and in the corner of the view
  (the confirmation corner). Enter repeats the last command; Esc backs out one step at a time.
  A yellow preview shows the result while you pick and type; undo / redo work per field.
- **Number boxes** take math and units (`10/2+3`, `1in`); a typed formula stays a parametric
  expression.
- **Sketches** have a solver: relations (added automatically while drawing: horizontal,
  vertical, coincident; or by hand) and Smart Dimensions (length, distance, angle, diameter).
  In Smart Dimension, cyan marks the next pick and orange marks selected geometry.
  Pick a sketch element and a straight model edge, endpoint, circular hole or origin
  in either order. Circular edges and a fillet's round corners use the center. A distance
  between parallel lines (or a point and a line) is drawn square to them, with extension lines.
  Click a dimension to select it: drag moves its label, double-click changes the value, Delete
  removes it (an entity's own number becomes free). Enter stores the projected reference
  as fixed construction geometry. It stays at that location if the source model changes.
  Esc cancels before adding the reference.
  Under-defined geometry is blue and can be dragged; fully defined is black, and the status bar
  says which. Drag or delete hand-drawn geometry like in SolidWorks.
- **Extrudes:** Blind, Through All, Mid-Plane, Up To Next / Vertex / Surface, Offset From
  Surface, Direction 2, draft while extruding, thin feature. Revolves go about a sketch
  centerline.
- **In the view:** drag an extrude's depth arrow (or double-click it to type), Instant3D arrows
  on faces, fillet radii, chamfer distances and shell thickness; hover a feature for its
  dimensions; Select Other; view cube with Previous / Next View; Isolate; mouse gestures
  (Shift + right-drag flick for a view); the right-click menu starts with a context toolbar.
- **Tree:** filter box, drag features into folders, a draggable rollback bar (always shown),
  rebuild-error icons and a What's Wrong list, missing references reported instead of silently
  moved picks. Rebuilds show progress and can be stopped (Esc).
- **Assemblies:** parts with mates, triad dragging, interference and clearance, exploded views,
  Edit Part in context (others faded), sub-assemblies that move as one, Motion Study (a motor
  turns a part until the first collision), named display states.
- **Drawings:** front / top / right / isometric views with hidden lines, overall dimensions, a
  section view A-A with hatching, a detail view at 2:1, hole diameters and a title block;
  exported as PDF or DXF.
- **Configurations:** named sets of parameter values and suppressed features, edited as a
  design table; Equations shows every parameter, its expression, value and where it is used.

## Coupled 3D impact preview

Open [the synthetic striker](tests/impact.cad.json) and click **Evaluate →
Live FEA** without selecting a part. Pause, scrub or replay the calculated
samples. Exit restores the original display. Only parts in `design.fea.bodies`
deform and only the listed `stops` act as fixed obstacles. An agent can set up
the study in advance using a design metadata edit.

* Set mesh `pitch` in mm, `durationMs`, output `samples` (2–500), optional
  `maxStepUs` and mass-proportional `dampingPerSecond`. Each flexible body
  needs `part`, `densityKgM3`, `youngMPa` and `poisson`. Elastic values can
  come from the assembly part. All coordinates are in the saved assembly pose.
* `supports` is a list of fixed boxes, each [[xmin,ymin,zmin],[xmax,ymax,zmax]].
  Without supports the body is free. Set initial `velocity` in mm/s or
  `forceN` as an XYZ vector distributed over free nodes inside `loadBox` for
  `pulseMs`. The configuration defines the excitation. Dragging the rigid
  mechanism is disabled during the transient replay. Drag a colored body
  and release to run a temporary pulse from rest. The pull setting converts
  screen-plane displacement in mm to force in N. The force acts for 15% of
  the configured duration and replaces earlier loads and velocities in that
  replay only. Exit and reopen to restore the original excitation.
* Optional `probe` fields are `part`, `at`, `axis` and `startMs`. The display
  estimates an oscillation rate from positive zero crossings of projected
  displacement at the nearest free target node. It requires two regular cycles.
  Multiple modes or drift can obscure the result. A mechanical oscillation
  estimate cannot establish perceived sound or acoustic decay.

This experimental small-deformation model fills a regular grid by triangle
scanlines, splits cells into linear tetrahedra, and advances lumped masses
with explicit time steps. Stress colors show the largest adjacent element
von Mises stress at each node using a common scale across the replay. The
contact count represents active node contacts sampled within a frame interval,
not separate impacts. Contact is frictionless with a penalty force. Thin
details can disappear, coarse grids can stiffen bending, and sharp edges,
deep initial penetration, grazing and fast contact can be missed. There is
no self-contact, sliding friction, yielding, fracture, joint compliance or
acoustic solver. Check convergence with smaller mesh and time steps, verify
clearances separately and compare to physical measurements before relying on
timing, stress, rebound or vibration estimates.

## Live plate FEA

Use this preview to study the in-plane motion of one flat assembly part. The other
parts keep their ordinary assembly mates. To try the controls on a small model,
open [the test cantilever](tests/plate.cad.json) and use the strip.
For a snap demonstration, open [the ramp latch](../engine/examples/ramp_latch.cad.json).
Make the leaf flexible, use Top view and Spring drag, and drag the slider right.
The ramp should deflect under the rounded post and return past the shoulder.
On return, hold the beam tip down to clear the flat side of the post.

1. Right-click the part in the tree and choose **Material…**. Set Young’s modulus
   in MPa and Poisson’s ratio. The carbon preset supplies illustrative values.
   Material is a document edit and is also used for mass. A part with an explicit
   appearance keeps its color.
2. In a model without a 3D study, select the part and use **Evaluate → Live FEA**.
   **Face on** brings the plate into view. The colored shape is drawn through
   occluding parts. Orange contours show rigid stops. **Stops** lets you change
   the set of active midplane sections. Fixed parts and parts locked directly to a
   fixed base start enabled. Check this list for interference or missing stops.
   To start directly in a study, use a part ID from the assembly, for example
   `cadmarkup ramp_latch.cad.json --view top --flexible leaf`. This uses the
   part's saved material. The view and study do not modify the file.
3. Drag the plate to deflect it, or drag a rigid arm to move the assembly.
   **Position** prescribes the grabbed node’s in-plane displacement. **Spring drag**
   connects the point to the cursor with a 20 N/mm spring. It also rejects an
   assembly step if stored energy rises above the previous step while total
   contact force exceeds the displayed limit. This adjustable preview limit
   starts at 100 N. It is independent of the part's strength.
   **Friction μ** sets the plate-to-stop coefficient for subsequent motion.
   It starts at zero. Use a measured value where available and repeat from
   Reset when comparing coefficients. Hover over the force summary to see
   each stop's total normal force.
4. Use **Hold on release** to keep one point displaced while grabbing a second.
   White crosses show the grips. **Release all** removes grips. **Reset** restores
   the original assembly pose, clears the grips and stress history, and solves
   for preload again with the selected stops. With repeated
   two-pin links, **Match hinge turns** favors a common incremental turn during
   dragging. The final projection still uses the document's mates.
5. Select stress, absolute maximum principal strain, or displacement. The stress
   scale retains the highest nodal value reached in this preview, with a 10 MPa
   minimum range. Stress colors follow a square-root scale to reveal low stresses.
   Green marks 25% of the range. The labels and readings remain in MPa.
   Strain and displacement use linear scales that follow the current maximum. Red is the top of
   the scale, never a pass/fail indicator. The forces shown are sums of magnitudes.
6. **Assume latched** is an optional ideal catch. While contact exists, it holds
   the current assembly pose until you deflect the plate clear of every active
   stop or turn the catch off. Leave it off to investigate contact and unloading.
   A held pose with this control on provides no evidence of physical retention.
7. **Exit** or a rebuild closes the study. Grips and fields are temporary.
   Ordinary dragged poses last until reset or rebuild.

The worker solves one load increment at a time. The viewport interpolates
between solved samples while waiting for the next result. Only the solver
updates contact, peak stress and the accepted assembly pose. The cursor can
move ahead of the solution at a difficult contact. A failed increment retries
at smaller steps before the preview returns to the last valid assembly pose.

For a repeatable viewport timing run, use the screenshot commands
`fea=turn:part_id,pivot_id,degrees,steps;checkpoint=sweep` after starting
the study. This turns the drag target around the pivot origin in the plate
plane. In the checkpoint, `fea.timing.paintMs` records paint events with
new samples. Run with a visible viewport. These timings include interpolated
frames and do not measure display scanout or solver iterations.

### Scope and limits

The study projects a part aligned to its local XY, YZ or XZ plane into a
constant-thickness mesh and uses corotational plane-stress triangles. Local patches
at picked mate mounts are fixed in the moving part frame. Without those picks
the minimum end of the longer axis is clamped. Check the reported mount count.
Hover over the material to see mesh pitch, contact allowance and elastic values.

Each step updates element rotations and stiffness while retaining a small-strain,
isotropic material law. The quasi-static solver follows changes in equilibrium
through large bends. A drop in elastic energy as the contact crosses a nose
indicates springback. Test reverse motion with **Assume latched** off.
This calculation cannot predict snap speed, sound or impact.

Rigid midplane sections act on the plate rim with a numerical allowance of
0.3 mesh pitches plus a compliant contact penalty weighted by boundary length.
The solver sweeps trial displacements for crossings. It limits the tangential
force to μ times the compressive normal force, using the relative movement of
each node and stop in the current increment. Small slip can accumulate across
increments. Contact forces and stress peaks depend on mesh and step size.
A fresh study and Reset infer
preload from the starting geometry. If initial contact fails to converge,
the preview tries a finer mesh once before asking you to choose stops.
If a hook already overlaps a stop, the
side of contact can be ambiguous. Start from a known pose and drag through
the engagement to preserve the approach direction. Narrow
features, close fits, concentrated point loads and support stresses are
mesh-sensitive. A projected stepped plate can overestimate local thickness.
There is no self-contact, inertia, hinge friction, out-of-plane bending or
ply failure model. The preview warns at
1% nodal strain and rejects a step above 5% or on failed convergence.
These are numerical guardrails. Validate critical results independently.

## Editing features

| Action | What happens |
| --- | --- |
| Click a feature | Highlight the faces it still owns on the completed model. |
| Double-click a feature or face | Keep the current build and display dimensions. Drag labels to move them. Double-click a value to modify it. Esc hides them. |
| Right-click → **Edit Feature** | Roll back to the operation, display dimensions and open the PropertyManager. OK accepts the group. Cancel restores the previous state. |
| Right-click → **Edit Sketch** | Roll back to the profile in its normal, orthographic editing view. Exiting restores the 3D camera. |

The tree nests a profile used by one feature underneath its owner. Shared sketches stay
in their own row. The numbers still show rebuild order. Expanding a folder or renaming a
feature leaves IDs and dependencies intact. Look for free sketch geometry, external
references and suppressed features. Inspect parents and children in the context menu.

### Changing a dimension

Try [the bracket](../engine/examples/bracket.cad.json). Double-click **Base plate**, then
its 5 mm depth. The blue Σ label means the number comes from a formula. **Modify** shows
the current value, unit and equation. Changing driver **t** updates the base and upright.
For a compound expression the default is **Edit equation**. Choose a specific numeric
driver to change it, or select **Make independent** and confirm **Unlink** for a local
number. A plain number can be edited directly or replaced with an equation such as
`=t+1`. Enter lengths in mm, cm or inches (in) and angles in degrees (deg).
The 3D preview uses a copy. Dismissing the box discards it. If regeneration fails after
accepting an edit, inspect **What's Wrong** or undo the change.

The PropertyManager and Properties protect linked numeric fields. Use their Σ or
equation control to modify them. **Expressions** reveals raw formulas and advanced
fields. Standard hardware sizes are references on the model. Change them in **Edit
Feature**. A sketch circle stored as a radius opens its linked radius for editing.

Expand **Design Parameters** and double-click a driver, or use **Evaluate → Equations**
for all parameters, including derived values and part-local drivers. Right-click there
to rename parameters, choose which to show, set labels and flex limits or keep an
interface fixed. Unit labels describe the stored value. They do not rescale it.
An active configuration override is edited in that configuration.

**Check Model** labels findings by severity. Double-click to find the affected feature.
**Flex Test** rebuilds independent variations and checks declared
[design requirements](../engine/README.md#flex-test). A successful rebuild alone cannot
establish that the design fits its intended use.

### Sketch editing

The origin and axes are drawn. Rotation is locked, middle/right-drag pans and the wheel
zooms. Double-click a displayed dimension to edit it. The toolbar draws
rectangles, circles and construction/guide lines. Its relation tools add parallel, perpendicular,
collinear, touch/tangent and equal relations: click the reference entity, then the entity to move.
**Symmetry** takes a source, target, then guide line. Rectangle sides and straight path segments can be
selected for line relations. Relations are saved with stable sketch-entity IDs and applied on every
rebuild; old index-based relations still open. One solver (Eigen) handles relations and
dimensions both when rebuilding and while you drag free points; see *Modeling by hand* above for
the full Sketch tab.

The tree's **Reference geometry** section contains permanent Origin, XY, XZ and YZ datums. Plane fields
offer these stable IDs directly. Custom face/frame references remain available in Expressions mode.
Stable IDs and geometric selectors avoid accidental rebinding, but a geometric change can still make a
reference or feature impossible to resolve; the app keeps the requested value and shows the error rather
than silently choosing different geometry. **Ask AI to fix** sends the exact feature JSON and error with
instructions to repair dependencies, preserve intent, and explain any impossible geometry.

Opening **Edit Feature** or **Edit Sketch** temporarily skips later features. The PropertyManager
replaces the tree for this session. Undo and redo step through changes inside the edit, including
driver changes. **✓** restores later features and keeps the whole session as one undo step.
**✕** restores the previous document and dirty state. Enter or Esc first finishes or cancels a
focused input. Opening another feature offers Apply / Discard / Cancel. Opening a file or closing
the window cancels the preview. External document changes close the editor.

The 3D labels cover rectangle and circle profiles, valued sketch relations, blind extrusions,
hole locations and selected feature fields such as pattern spacing, counts, radii and thickness.
Some features use a leader to an owned face or the body center. A label describes its original
input, which may differ from an edge length after later cuts or fillets. Use **Edit Feature**
or **Edit Sketch** for unsupported fields, complex profiles and detailed selectors. Label
positions are temporary. Previewing a dimension needs a current 3D result and can be unavailable
during sketch editing or a failed build. Raw structured fields in **Expressions** and direct
document edits still require care when replacing entire arrays.

Fillet and chamfer editing picks edges, and shell editing picks faces, on the body immediately
before that feature. Click to add or remove; the list shows the resolved items and ×/Delete
removes one. Original geometric rules are preserved with `near` additions and `exclude` entries,
never converted to raw `ids`. Uncheck **Pick on the pre-feature body** to see the rebuilt model
through this feature; later features remain rolled back until editing finishes. Double-clicking
while picking is just one pick; it never opens another
editor. Selected items and hover use different highlight colors. Normal picking and markup are
restored when the editor closes.

## Build (Windows, MSYS2)
Same toolchain as the engine (see `engine/README.md`), plus Qt 6:

```sh
C:\msys64\usr\bin\bash.exe -lc "pacman -S --needed --noconfirm mingw-w64-ucrt-x86_64-{qt6-base,qt6-httpserver,qt6-tools,qt6-svg}"
export PATH=/c/msys64/ucrt64/bin:$PATH
cmake -S app -B app/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build app/build
app/build/cadmarkup.exe engine/examples/bracket.cad.json
```

**Installer:** `bash app/deploy.sh` builds `app/dist/CAD Markup/` (the app with every DLL it
needs, ~270 MB), checks that it starts and renders with only Windows on `PATH` (no MSYS2),
and, if [Inno Setup 6](https://jrsoftware.org/isinfo.php) is installed, makes
`app/dist/CADMarkup-Setup.exe` with a Start menu entry, a desktop icon and the app icon.
Install Inno Setup once with `winget install JRSoftware.InnoSetup`.
The script refuses to run while CAD Markup runs from `app/dist` (its files are locked, and
deleting half of them would break that copy). `DIST=<folder>` writes somewhere else,
`--no-check` skips the start check.

## Releases and updates (Velopack)

Installed copies update themselves. Every merge to `main` that touches `app/` or `engine/`
runs `.github/workflows/release.yml`: it builds the app, packs it with
[Velopack](https://velopack.io) and publishes a GitHub pre-release `v<version>-dev.<n>` for
the **dev** channel. Running the workflow by hand with `channel=stable` makes a **stable**
release `v<version>` (bump `project(... VERSION ...)` in `app/CMakeLists.txt` first).

- **Install:** download `CADMarkup-<channel>-Setup.exe` from the GitHub release and run it:
  per user in `%LocalAppData%\CADMarkup`, no admin prompt, Desktop and Start menu shortcuts.
  Not signed yet, so Windows SmartScreen asks once (More info → Run anyway); updates don't.
- **In the app:** it checks at start and every hour, downloads in the background (a delta of a
  few KB to MB when it can) and shows **Update ready · Restart** in the top bar. It never
  restarts by itself; clicked while an agent is working, it restarts when the turn ends. The
  same file, unsaved changes (via the autosave) and the open chat come back. A downloaded
  update is also applied the next time the app starts. After an update, **What's new** lists
  the pull requests in it.
- **Help → Check for updates**, **Help → Go back to the previous version…** (downloads the
  release before this one, and skips the version you left until a newer one comes out).
- `updates.log` (in `%LocalAppData%\CAD Markup\CAD Markup`) records checks, downloads and restarts.
- **Old files keep opening:** `.cad.json` files carry a `version`; when the format changes, bump
  `kDocumentVersion` in `engine/src/model.h` and add a step to `migrateDocument()`. A file
  from a newer app is refused with a hint to update.

`bash app/release.sh <version> <channel> [--publish]` does the same locally (needs the .NET
SDK and `dotnet tool install -g vpk --version 1.2.161`). To try an update end to end without
GitHub: pack two versions into one folder with `PACK_ID=CADMarkupTest SHORTCUTS= NO_DOWNLOAD=1
OUT=<folder>`, install the first with `<folder>/CADMarkupTest-dev-Setup.exe -s -t <dir>`, and
start it with `CAD_MARKUP_UPDATE_URL=<folder>` (and `CAD_MARKUP_PROFILE` for separate settings;
`CAD_MARKUP_TEST_AUTORESTART=1` restarts as soon as the update is ready). A build run from
`app/build` has no `velopack.dll`, so it never updates.

**Files:** Windows chooses programs by the last extension, so `model.cad.json` is a `.json`
file to Windows. The installer adds CAD Markup to *Open with* for `.json` rather than
taking over all JSON files; the app also opens a file passed on the command line.

## Code map
| file | what |
|---|---|
| `src/appmodel.*` | document + undo history (`engine/src/docops.h`), rebuilds on a worker thread |
| `src/viewer.*` | OpenCascade view in a Qt widget, picking, highlights, change flashes |
| `src/panels.*` | feature tree, properties, parameters |
| `src/dimensions.*` | on-model dimension placement, Modify and preview |
| `src/editfeature.*` | typed Edit Feature forms (the PropertyManager), live preview controls, resolved pick list |
| `src/commandbar.*` | the SolidWorks-style command bar (Features / Sketch / Evaluate / Markup tabs) |
| `src/sketcheditor.*` | on-model sketch geometry, direct dimensions, drawing and relation tools |
| `src/sketchtools.*` | sketch drawing and editing tools (lines, arcs, slots, trim, offset, convert...) |
| `src/drawing.*` | 2D drawings: views, hidden lines, sections, details, dimensions, PDF / DXF |
| `src/mainwindow.*` | window, menus, files, autosave/recovery, theme |
| `src/relay.*` | authenticated MCP endpoint, CAD tools and Desktop client |
| `src/revision.cpp` | staged builds, input checks, validation and publishing |
| `src/bambu.cpp` | selection, local STL snapshot and Studio launch |
| `src/physics.cpp`, `src/viewer_plate.cpp` | study controls, deformation display and interaction |
| `src/claudeprocess.*` | send and resume with the Codex and Claude Code CLIs |
| `src/providerchats.*`, `src/chatsettings.cpp` | provider history and model, effort and chat pickers |
| `src/chatpanel.*` | the chat sidebar: marks with notes, change cards, sign-in |
| `src/viewer_markup.cpp` | markup tools on the view, numbered badges, reference meshes |
| `src/sheet.*` | Sketchbook sheets: entities in mm, their text for the assistant |
| `src/sketchbook.*` | the Sketchbook editor (2D canvas, tools, snapping) and the image sent to the assistant |
| `src/markup.*` | the marks (pin / stroke / arrow / measure) and their text for the assistant |
| `src/theme.*` | colors (light / dark), the style sheet, line icons |
| `src/kicad.*` | KiCad boards: finding kicad-cli, the STEP export in the background, its cache |
| `src/stepcheck.*` | loads a STEP file in a helper process first (a crash there doesn't close the app) |
| `ai/modeling-playbook.md` | rules for the AI |

## Checking the UI without clicking

Use `fulltools` before clicking commands on the hidden manual tabs and `reviewtools`
to return to review mode. In an impact study, `fea=frame:12;checkpoint=hit` records
frame index 12 for inspection. For visibility history try
`partaction=hide:box;undo;checkpoint=shown;redo;checkpoint=hidden` on
[the folder fixture](tests/part_folders.cad.json). Compare `hiddenParts`,
`transparentParts`, `modelDirty` and `isolated` across the checkpoint JSON files.

For assembly motion, `CAD_MARKUP_DEMO_COMMANDS="partdrag=lid:40,0;checkpoint=out;partdrag=lid:-40,0,4"`
on `engine/examples/box_and_lid.cad.json` sends a burst of moves, then drags back in four steps,
waiting for each solve. The optional third number enables `dragStepMs` in the shot report. It
measures time spent waiting for each move and processing queued UI events, excluding the
initial pick and final release. Display latency needs a separate measurement.

`cadmarkup [file] --shot out.png [--demo] [--light|--dark]` opens the file, optionally draws
a pin, a stroke, an arrow and a measurement like a user would (`--demo`), saves a
screenshot of the window and quits. Set `CAD_MARKUP_PROFILE` to a folder to run a second
copy next to the one you use (its own settings and connection file), `CAD_MARKUP_CLAUDE`
to `test/fake-claude.mjs` to stand in for Claude Code, and `CAD_MARKUP_DEMO_SEND` to a
message to send it ("tool please" asks for a permission; add `CAD_MARKUP_DEMO_ALLOW=1` to
click Allow). `CAD_MARKUP_LIBRARY` puts saved models in another folder. Add `--edit <featureId>`
to open its 3D feature editor, or `--edit-sketch <sketchId>` for the 2D sketch editor, before the shot;
`--edit-pick <zero-based-edge-index>` also toggles an edge and leaves the full preview visible. For example:
`cadmarkup app/tests/edit_feature.cad.json --shot out.png --edit top_fillet --edit-pick 3 --light`.
With a sketch open, `CAD_MARKUP_DEMO_SKETCH=dimension` changes its first displayed dimension to 70;
`expression` saves an expression through advanced mode, `invalid` checks rejection of a negative dimension,
and `relation` adds a tangent relation between the second and third entities. `CAD_MARKUP_DEMO_NUMERIC=1`
checks numeric/advanced feature fields, `CAD_MARKUP_DEMO_MODE_SWITCH=roundtrip` switches between a sketch
and its dependent feature, and `CAD_MARKUP_DEMO_REPAIR=1` sends an intent-preserving repair request.
The screenshot report includes the active mode/camera, datum references, dimension/relation counts and
edited feature JSON.

For the bracket, set `CAD_MARKUP_DEMO_COMMANDS` to
`treedouble=base;wait=500;modify=depth:default:8;checkpoint=changed;undo;redo;modify=depth:#:7;roundtrip`.
The last step saves to a new file beside the screenshot and reopens it. Each run needs
a fresh output name. The middle field of `modify` selects the default mode, an explicit
driver name, `#` for independence, `cancel` for a cancelled preview or `capture` to
record the open dialog. Inspect both the normal and Windows screen captures.
