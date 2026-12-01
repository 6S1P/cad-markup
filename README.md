# CAD Markup

**Point at your CAD model instead of describing it.** Draw on the 3D model, press Send, and your
AI coding agent gets every mark as exact coordinates in mm, plus screenshots.

![Marking up a bracket in CAD Markup: a pin on the boss, a red stroke on the gusset, a green arrow off the base plate, then Send and the agent replies](docs/demo.gif)

"Make the second boss from the left, on the underside, a bit taller" is slow to write and easy to
get wrong. With CAD Markup you click the boss, type "30 mm tall" and send it. The agent receives:

```
#1 PIN [change] on body "Boss" at (57.37, 18.26, 18.56), surface normal (0.74, -0.67, 0) — "Make the boss 30 mm tall"
#2 STROKE [remove] on body "Gusset" freehand, 13 pts, centroid (22.53, 22.38, 17.01), ...
#3 ARROW [add] on body "Base plate" from (73.31, 25.89, 5) to (77.09, 38.73, 15.66), length 17.11 mm
```

It's a small local web app (three.js) plus an MCP server. It works with **Claude Code** (terminal,
desktop app, IDE) and **Codex**, and with any MCP client that runs stdio servers. Everything stays
on your machine.

## Desktop app (new)

`app/` is a standalone Windows CAD app: the parametric engine, an OpenCascade 3D view, a feature tree and Claude in a chat sidebar (no API key: it relays to Claude Code sessions). See [app/README.md](app/README.md).

## Quick start

You need [Node.js](https://nodejs.org) 18.17 or newer.

**Claude Code:**

```sh
claude mcp add --scope user cad-markup -- npx -y github:6S1P/cad-markup
```

**Codex:** add to `~/.codex/config.toml`:

```toml
[mcp_servers.cad-markup]
command = "npx"
args = ["-y", "github:6S1P/cad-markup"]
# wait_for_markup waits until you press Send (up to 600 s by default), so allow long tool calls
tool_timeout_sec = 900
```

Then start a new session and ask: *"Show my model in CAD Markup."*

The first start takes a little longer while npx downloads it.

### Try it without an agent

```sh
git clone https://github.com/6S1P/cad-markup.git
cd cad-markup
npm install
npm run demo
```

This loads a sample bracket, waits for you to press Send, and prints exactly what an agent would
receive.

## Works with your CAD tool

CAD Markup shows mesh files (STL, OBJ, GLB, 3MF). The agent exports them from your CAD tool and
maps your marks back onto the design. The server tells the agent how to export them for:

| CAD | How the agent gets the model |
| --- | --- |
| **Fusion** | through a Fusion MCP server (a script exports one STL per component) |
| **FreeCAD** | through a FreeCAD MCP server or the Python console (`Mesh.export`) |
| **CadQuery / build123d** | the agent's own code (`cq.exporters.export`, `export_stl`) |
| **OpenSCAD** | `openscad -o part.stl part.scad` |
| **KiCad** (boards) | `kicad-cli pcb export glb` |
| Anything else | export STL/OBJ/GLB/3MF yourself, or drop the files onto the app |

Marks come back in the coordinates of the exported files, so export in mm and keep the model's
own origin.

## Using it

The app runs at <http://127.0.0.1:4317/>. It opens in its own window the first time a model is
shown (an Edge app window on Windows, your default browser on macOS and Linux). Inside the Claude
desktop app you can ask Claude to open it in the browser pane instead, so it sits beside the chat.
If no browser can be opened (for example over SSH), the agent tells you the URL.

1. Ask the agent to show your model.
2. Mark it up:
   - **V** orbit or select, **P** pen on the surface, **N** pin with a note, **A** arrow, **M** measure, **E** erase
   - Colours: **1** red = remove, **2** green = add, **3** blue = change, **4** amber = note.
     Picking a colour also recolours the selected mark.
   - **F** fit, **X** X-ray, **Ctrl+Z** undo, **Del** deletes the selected mark
3. Write what you want and press **Send** (Ctrl+Enter).

You can also drop STL, OBJ, GLB or 3MF files onto the app to look at them without an agent.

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
- Sketches are marks like any other, with a number, a colour and a note, and can be edited again later. The agent
  receives each entity in plane coordinates (u, v) and in model 3D (mm), plus each plane's definition.

### Sketchbook

**Sketchbook** in the top bar switches to blank 2D sheets for ideas that don't start on a model: a new
part, a profile, a layout. Sheets are in real mm with a grid; each has its own origin (the crosshair),
x right and y up.

- Tools: **P** freehand, **L** line, **R** rectangle, **C** circle, **A** arrow, **D** dimension, **T** text,
  **E** erase, **V** pan. Shift snaps lines to 15° and makes squares. Points snap to the grid (untick Snap to stop).
- Wheel zooms, middle/right-drag or Space pans, **F** fits, **Ctrl+Z** / **Ctrl+Y** undo and redo, **1–4** colours.
- **+** adds a sheet; double-click a sheet's tab to rename it.
- Sheets stay in this browser between reloads. Everything on them goes with the next **Send**: each entity in
  mm (numbered per sheet, e.g. `S1#2`), plus an image of each sheet. If you only drew on sheets, the 3D
  screenshots are left out.

## Talk to Claude in the app

The sidebar is a chat. Type a message, draw on the model, or both, and press Enter. Replies
appear in the same sidebar, so you never have to switch windows. Marks stay on the model after
you send them; they are only sent again if you change them.

There are two kinds of sessions in the menu at the top of the sidebar:

- **Sessions you already have** (Claude Code, Codex...) that connected through this MCP server.
  They answer in the sidebar with `reply_in_app` and keep listening (`wait_for_markup`) until you
  say you're done. If a session isn't listening, your message waits for it, and the thread says so.
- **New sessions started from the app** (**+ New**, marked *(app)*): pick a project folder and the
  app runs Claude Code there. Replies stream in as they are written, tool steps show as short
  lines, and anything that needs permission (commands, web access, and file edits unless you let
  it edit freely) shows up as an **Allow / Deny** card. **Stop** ends the current turn.
  These are ordinary Claude Code sessions saved on disk: **⋯ → Continue in Claude** gives you the
  `claude --resume <id>` command to open the same conversation in a terminal (stop it in the app
  first). They use Claude Code's own login: if you only use the Claude desktop app, run `claude`
  in a terminal once and type `/login`.

## Which session receives it

Every agent session that has the server configured shows up in the sidebar's session menu. One
process (the first to start) serves the app; the others register with it, and if it exits, the
next one takes over, so the app keeps working while sessions come and go. Sessions started from
the app run inside that process, so they stop if it exits; your next message starts them again.

The session that showed the model is picked by default. A green pulsing dot means that session is
actively waiting (`wait_for_markup`) or working. Otherwise the markup waits in that session's inbox
until the agent calls `get_markup` (for example when you say "check my markup").

How a session is named in the menu, first match wins:

1. In the Claude desktop app on Windows: the session's own title from the sidebar (read-only; follows renames).
2. `session_name` passed by the agent to `show_model`. Ask your agent to set it ("call yourself *bracket redesign*").
3. `CAD_MARKUP_SESSION_NAME` in the MCP server's environment (`claude mcp add -e CAD_MARKUP_SESSION_NAME=...`,
   or `env` in Codex's `config.toml`).
4. The name of the folder the agent was started in.

## What the agent receives

- Your message
- Every mark, numbered, with its intent, note and body name. Pins have a point and a surface
  normal. Strokes have decimated points, a centroid, a bounding box and an average normal.
  Arrows have start, end and direction. Measurements have their length. All values are in
  model coordinates, in mm.
- Up to three screenshots: your current view, a close-up of the marks, and an overview.
  Each one has numbered badges.
- Sketchbook sheets with anything on them: 2D entities in mm (lines, rectangles, circles, arrows,
  dimensions, text, freehand) and an image of each sheet.

## Tools

| Tool | Purpose |
| --- | --- |
| `show_model` | Load STL/OBJ/GLB/3MF parts into the app |
| `wait_for_markup` | Block until you press Send |
| `get_markup` | Read queued or latest markup without waiting |
| `reply_in_app` | Post a message into the app's thread |
| `open_viewer` | Open the app in a window |

## Troubleshooting

- **"Port 4317 is used by another program."** Set `CAD_MARKUP_PORT` to a free port in the MCP
  server's environment (`claude mcp add -e CAD_MARKUP_PORT=4318 ...`). Every session must use the
  same port.
- **The app says "No agent session connected."** Start a new agent session after adding the server,
  then ask it to show your model. Check `claude mcp list` (or Codex's config) shows `cad-markup`.
- **Codex stops waiting after a minute.** Raise `tool_timeout_sec` as in the quick start.
- **The agent can't export my model.** It needs a way into your CAD tool (an MCP server for it, or
  code that builds the model). Otherwise export the files yourself and drop them onto the app.
- **"rejected this session's token."** Two sessions use different data folders. Give all of them
  the same `CAD_MARKUP_DATA`, or none.
- **Coming from CAD Sketch?** It's the same tool, renamed. Old `CAD_SKETCH_*` settings and the
  `~/.cad-sketch` folder still work. Re-add the server under the new name when convenient.

## Privacy and security

- **Everything stays on your machine.** Models you show and markup you send are stored under `data/`
  (or `~/.cad-markup/` when run through npx). That folder is git-ignored and never uploaded by
  CAD Markup. The newest 3 models and 30 submissions are kept (`CAD_MARKUP_KEEP_MODELS`,
  `CAD_MARKUP_KEEP_SUBMISSIONS`). What you send does go to your agent, and from there to its model
  provider, like anything else you type into it.
- The app is served on `127.0.0.1` only. Because any web page in your browser can still reach
  localhost, the hub also requires a random token that changes every time it starts. Agent
  sessions read it from `data/hub-<port>.token` (readable only by you); the app gets it inside its
  own page, which other sites cannot read. Requests from other origins are refused.
- `show_model` only copies files with model extensions and refuses symbolic links.
- The chat history is kept in `data/messages.json` and the app-started sessions in `data/chats.json`.
  Starting a session from the app needs the same token as everything else, so other web pages
  cannot start one.

## Configuration

| Variable | Default | Purpose |
| --- | --- | --- |
| `CAD_MARKUP_PORT` | `4317` | Port of the app and hub |
| `CAD_MARKUP_DATA` | `data/` next to `server.mjs` (`~/.cad-markup` via npx) | Where models, markup and the token live. All sessions must use the same one. |
| `CAD_MARKUP_SESSION_NAME` | folder name | Label in the session menu |
| `CAD_MARKUP_NO_BROWSER` | unset | Never open a browser window |
| `CAD_MARKUP_CLAUDE` | `claude` on PATH | Claude Code executable for sessions started from the app |

## Running from a clone

To change the code, or to pin a version you control:

```sh
git clone https://github.com/6S1P/cad-markup.git
cd cad-markup && npm install
claude mcp add --scope user cad-markup -- node /absolute/path/to/cad-markup/server.mjs
```

For Codex use `command = "node"`, `args = ["/absolute/path/to/cad-markup/server.mjs"]`.

## Development

```sh
npm test       # spawns the server over stdio, checks the full loop and the access rules
npm run demo   # act as one agent session with a sample model
```

Ideas and bug reports are welcome in [issues](https://github.com/6S1P/cad-markup/issues). See
[CONTRIBUTING.md](CONTRIBUTING.md) for how changes get in.

## License

[MIT](LICENSE)
