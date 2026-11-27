# CAD Sketch

Draw on your CAD model in 3D and send the markup straight to a Claude Code session.

```
Fusion ──(Claude exports via the Fusion connector)──► show_model ──► CAD Sketch app
                                                                         │ you draw + write
Claude ◄── wait_for_markup / get_markup ◄── Send to: <session> ◄─────────┘
```

## Setup (once)

```powershell
cd <this folder>
npm install
claude mcp add --scope user cad-sketch -- node "<this folder>\server.mjs"
```

Every new Claude Code session now has the CAD Sketch tools. The app runs at
http://127.0.0.1:4317/. Inside the Claude desktop app, ask Claude to open it in the
browser pane so it sits beside the chat. Otherwise it opens as its own window.

## Using it

1. Ask Claude: *"Show my Fusion model in CAD Sketch."*
2. Mark it up:
   - **V** orbit or select, **P** pen on the surface, **N** pin with a note, **A** arrow, **M** measure, **E** erase
   - Colours: **1** red = remove, **2** green = add, **3** blue = change, **4** amber = note.
     Picking a colour also recolours the selected mark.
   - **F** fit, **X** X-ray, **Ctrl+Z** undo, **Del** deletes the selected mark
3. Write what you want and press **Send to Claude** (Ctrl+Enter).

### Mouse and view (SolidWorks style)

| Action | Mouse / key |
| --- | --- |
| Rotate (about the point under the cursor) | middle-drag |
| Pan | Ctrl + middle-drag, or right-drag |
| Zoom | wheel (about the cursor), or Shift + middle-drag |
| Roll | Alt + middle-drag, Alt + ←/→ |
| Standard views | Ctrl+1 Front · 2 Back · 3 Left · 4 Right · 5 Top · 6 Bottom · 7 Iso · 8 Normal to |
| Rotate 15° / 90° | arrow keys / Shift + arrows |

The gear in the top bar switches to a **Trackpad** scheme (left-drag rotates) and can reverse the wheel.

### Section view

**Section** in the top bar cuts the model on any plane. Pick the plane, drag the offset, flip the side.
Cut faces are filled orange. Picking and drawing ignore the part that's cut away, so you can mark up the inside.

### Reference planes and sketches

- **Plane** button: create a plane offset from Front / Top / Right or another plane, or on a face you click.
  Planes are listed in the **Planes** panel. Tick to show, click to select, then sketch or use Normal To.
- **Sketch** (S): sketch on the selected plane, or click a plane or face to sketch on. The view turns normal to
  the plane. Tools: **L** line (click to chain, double-click / right-click / Esc to end), **R** rectangle,
  **C** circle, **P** freehand. Snaps to the grid (Alt to bypass), to sketch points, and to horizontal or vertical.
  Live dimensions are shown. Press **✓** (Enter) to finish or **✗** to discard.
- Sketches are marks like any other, with a number, a colour and a note, and can be edited again later. Claude receives
  each entity in plane coordinates (u, v) and in model 3D (mm), plus each plane's definition.

## Which session receives it

Each Claude Code session that has the server configured shows up in the **Send to** menu.
The session that sent the model is picked by default. A green pulsing dot means that
session is actively waiting (`wait_for_markup`). Otherwise the markup waits in that
session's inbox until Claude calls `get_markup` (for example, when you say "check my sketch").

Set `CAD_SKETCH_SESSION_NAME` in a session's environment, or let Claude pass
`session_name`, to give it a friendly label.

## What Claude receives

- Your message
- Every mark, numbered, with its intent, note and body name. Pins have a point and a surface
  normal. Strokes have decimated points, a centroid, a bounding box and an average normal.
  Arrows have start, end and direction. Measurements have their length. All values are in
  model coordinates, in mm.
- Up to three screenshots: your current view, a close-up of the marks, and an overview.
  Each one has numbered badges.

Everything is also saved under `data/submissions/<timestamp>/`.

## Tools

| Tool | Purpose |
| --- | --- |
| `show_model` | Load STL/OBJ/GLB/3MF parts into the app |
| `wait_for_markup` | Block until you press Send |
| `get_markup` | Read queued or latest markup without waiting |
| `reply_in_app` | Post a message into the app's thread |
| `open_viewer` | Open the app in a window |
