# CAD Sketch

Draw on your CAD model in 3D and send the markup straight to your AI coding agent.

CAD Sketch is a small local web app (three.js) plus an MCP server. Your agent exports the
model (for example from Fusion through a Fusion MCP connector) and shows it in the app. You
drop pins with notes, draw on the surface, add arrows and measurements, sketch on reference
planes or look inside with a section view, then press **Send**. The agent receives every mark
in model coordinates (mm) plus screenshots with numbered badges, and can act on them.

Works with **Claude Code** (terminal, desktop app, IDE) and **Codex**, and with any MCP client
that runs stdio servers.

![A bracket marked up in CAD Sketch: a pin on the boss, a red stroke on the gusset, a green arrow off the base plate](docs/screenshot.jpg)

```
CAD tool ──(agent exports STL/OBJ/GLB/3MF)──► show_model ──► CAD Sketch app
                                                                 │ you draw + write
Agent ◄── wait_for_markup / get_markup ◄── Send to: <session> ◄──┘
```

## Install

Needs [Node.js](https://nodejs.org) 18.17 or newer.

### Claude Code

1. Get the code:
   ```sh
   git clone https://github.com/charlieliu333/cad-sketch.git
   cd cad-sketch
   npm install
   ```
2. Register it for all your sessions (use the absolute path to `server.mjs`):
   ```sh
   claude mcp add --scope user cad-sketch -- node /absolute/path/to/cad-sketch/server.mjs
   ```
3. Start a new session and ask: *"Show my Fusion model in CAD Sketch."*

### Codex

1. Clone and `npm install` as above.
2. Add to `~/.codex/config.toml`:
   ```toml
   [mcp_servers.cad-sketch]
   command = "node"
   args = ["/absolute/path/to/cad-sketch/server.mjs"]
   # wait_for_markup blocks until you press Send (default up to 600 s), so allow long tool calls
   tool_timeout_sec = 900
   env = { CAD_SKETCH_SESSION_NAME = "Codex" }
   ```
3. Start Codex and ask it to show your model in CAD Sketch.

### Without cloning (npx)

`package.json` has a `bin` entry, so the server can run straight from GitHub:

```sh
claude mcp add --scope user cad-sketch -- npx -y github:charlieliu333/cad-sketch
```

(For Codex: `command = "npx"`, `args = ["-y", "github:charlieliu333/cad-sketch"]`.) When run this
way, models and markup are kept in `~/.cad-sketch/` instead of `data/`. The first start is slower
while npx downloads it.

### Try it without an agent

```sh
npm run demo
```

This acts as one agent session: it loads a sample bracket, waits for you to press Send, and
prints exactly what an agent would receive.

## Using it

The app runs at <http://127.0.0.1:4317/>. It opens in its own window the first time a model is
shown (Edge app window on Windows, your default browser on macOS and Linux). Inside the Claude
desktop app you can ask Claude to open it in the browser pane instead, so it sits beside the chat.
If no browser can be opened (for example over SSH), the agent tells you the URL.

1. Ask the agent to show your model.
2. Mark it up:
   - **V** orbit or select, **P** pen on the surface, **N** pin with a note, **A** arrow, **M** measure, **E** erase
   - Colours: **1** red = remove, **2** green = add, **3** blue = change, **4** amber = note.
     Picking a colour also recolours the selected mark.
   - **F** fit, **X** X-ray, **Ctrl+Z** undo, **Del** deletes the selected mark
3. Write what you want and press **Send to Claude** (Ctrl+Enter).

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

## Which session receives it

Every agent session that has the server configured shows up in the **Send to** menu. One process
(the first to start) serves the app; the others register with it, and if it exits, the next one
takes over, so the app keeps working while sessions come and go.

The session that showed the model is picked by default. A green pulsing dot means that session is
actively waiting (`wait_for_markup`). Otherwise the markup waits in that session's inbox until the
agent calls `get_markup` (for example when you say "check my sketch").

How a session is named in the menu, first match wins:

1. In the Claude desktop app on Windows: the session's own title from the sidebar (read-only; follows renames).
2. `session_name` passed by the agent to `show_model`. Ask your agent to set it ("call yourself *bracket redesign*").
3. `CAD_SKETCH_SESSION_NAME` in the MCP server's environment (`claude mcp add -e CAD_SKETCH_SESSION_NAME=...`,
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

## Tools

| Tool | Purpose |
| --- | --- |
| `show_model` | Load STL/OBJ/GLB/3MF parts into the app |
| `wait_for_markup` | Block until you press Send |
| `get_markup` | Read queued or latest markup without waiting |
| `reply_in_app` | Post a message into the app's thread |
| `open_viewer` | Open the app in a window |

## Privacy and security

- **Everything stays on your machine.** Models you show and markup you send are stored under `data/`
  (or `~/.cad-sketch/` when run through npx). That folder is git-ignored and never uploaded by
  CAD Sketch. The newest 3 models and 30 submissions are kept (`CAD_SKETCH_KEEP_MODELS`,
  `CAD_SKETCH_KEEP_SUBMISSIONS`). What you send does go to your agent, and from there to its model
  provider, like anything else you type into it.
- The app is served on `127.0.0.1` only. Because any web page in your browser can still reach
  localhost, the hub also requires a random token that changes every time it starts. Agent
  sessions read it from `data/hub-<port>.token` (readable only by you); the app gets it inside its
  own page, which other sites cannot read. Requests from other origins are refused.
- `show_model` only copies files with model extensions and refuses symbolic links.

## Configuration

| Variable | Default | Purpose |
| --- | --- | --- |
| `CAD_SKETCH_PORT` | `4317` | Port of the app and hub |
| `CAD_SKETCH_DATA` | `data/` next to `server.mjs` (`~/.cad-sketch` via npx) | Where models, markup and the token live. All sessions must use the same one. |
| `CAD_SKETCH_SESSION_NAME` | folder name | Label in the Send to menu |
| `CAD_SKETCH_NO_BROWSER` | unset | Never open a browser window |

## Development

```sh
npm test       # spawns the server over stdio, checks the full loop and the access rules
npm run demo   # act as one agent session with a sample model
```

See [CONTRIBUTING.md](CONTRIBUTING.md) for how changes get in.

## License

[MIT](LICENSE)
