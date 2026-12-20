# CAD Markup

A Windows CAD app where you **mark up a part and Claude builds it**. You draw on the 3D
model (numbered pins, strokes, arrows, measurements), write what you want in the chat,
and Claude edits a parametric feature tree that an OpenCascade engine rebuilds into an
exact solid. You see every change in the tree and on the model, and can undo any of it.
You can also model by hand with SolidWorks-style tools (sketches with a solver, extrudes,
sweeps, lofts, sheet metal, assemblies with mates, drawings); both ways edit the same feature
tree.

![CAD Markup: a bracket with numbered marks, the feature tree and the chat](app/screenshot.png)

- **Markup-first.** The screen is the model with markup tools, a numbered feature tree and a
  chat. Every mark gets a number on the model and a row in the chat with its own note.
- **Editable dimensions.** Double-click a feature to see dimensions on the finished part.
  A linked value opens **Modify** with its equation and drivers. Use **Edit Feature** or
  **Edit Sketch** for rollback. [Editing guide](app/README.md#editing-features)
- **SolidWorks-style by hand.** A command bar (Features / Sketch / Evaluate / Markup), a
  PropertyManager with live yellow previews, drag handles in the view, a rollback bar,
  configurations, analyses (mass, draft, thickness, interference) and 2D drawings (PDF / DXF).
- **Assemblies.** Several parts in one file: sub-assemblies, instances, mates, part
  parameters, a shared skeleton, revisions, KiCad boards that update live.
- **Real CAD underneath.** The engine (`engine/`) turns a `.cad.json` feature tree into a
  B-rep solid, exports STEP, and explains its errors with suggestions.
- **Your own Claude login, no API key.** The app starts Claude Code sessions for you, or a
  Claude Code session you already have can join through the MCP bridge (`server.mjs`).

## Install

Download `CADMarkup-Setup.exe` from the releases (or build it, below) and run it. It adds a
Start menu entry, a desktop icon and *Open with* for `.cad.json` files.

You also need [Claude Code](https://claude.com/claude-code) (`npm install -g @anthropic-ai/claude-code`).
If it isn't signed in, the app shows a *Sign in* card in the chat; no terminal needed.

## Using it with Claude

1. Open the app, import a STEP/STL (Ctrl+I or drop it on the window) or start from a plate.
2. Click **+ New** in the chat: the app starts a full Claude Code session (shell, files, git,
   web, your MCP servers) with the CAD tools added. Actions that need your OK show an Allow /
   Deny card in the chat.
3. Mark up the model, add notes to the marks, type what you want, press **Send**. Claude
   gets your text, each mark (type, intent, note, coordinates in mm, the feature under it)
   and a screenshot with the numbers on it, then edits the model. Each reply shows a change
   card: click a line to select it, ↶ to undo just that line.

The chat's **Auto** model plans new parts on your default model and does quick edits on
Sonnet. The full guide (Claude, modeling by hand, mouse, tree, files) is in
[app/README.md](app/README.md).

### A Claude Code session you already have

Add the bridge once; then any session can work on the model open in the app:

```sh
claude mcp add --scope user cad-markup -- npx -y github:6S1P/cad-markup
```

Say *"listen to the CAD app"* in that session; it shows up in the app's chat and answers
there. The bridge forwards the `cad_*` tools (`cad_listen`, `cad_reply`, `cad_read`,
`cad_edit`, `cad_select`, `cad_view`, `cad_flex`, `cad_export_step`, `cad_save`, `cad_open`) to the app, using the port and
token the app writes to `~/.cad-markup/desktop.json`. If the app isn't open, the tools say so.

## Build from source (Windows, MSYS2)

```sh
C:\msys64\usr\bin\bash.exe -lc "pacman -S --needed --noconfirm mingw-w64-ucrt-x86_64-{gcc,cmake,ninja,opencascade,nlohmann-json,eigen3,doctest,qt6-base,qt6-httpserver,qt6-tools,qt6-svg}"
export PATH=/c/msys64/ucrt64/bin:$PATH
cmake -S engine -B engine/build -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build engine/build
ctest --test-dir engine/build --output-on-failure
cmake -S app -B app/build -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build app/build
ctest --test-dir app/build --output-on-failure
app/build/cadmarkup.exe engine/examples/bracket.cad.json
```

`bash app/deploy.sh` makes the installable folder and, with Inno Setup, the installer (see
[app/README.md](app/README.md)). Engine details (feature format, selectors, CLI, Linux build)
are in [engine/README.md](engine/README.md).

## Repository layout

| path | what |
|---|---|
| `app/` | the desktop app (Qt 6): view, markup, feature tree, chat, the CAD tools relay |
| `app/ai/modeling-playbook.md` | the modeling rules Claude reads before editing |
| `engine/` | the parametric engine (C++17 + OpenCascade), its CLI, tests and examples |
| `server.mjs` | the MCP bridge for Claude Code sessions you already have (`npm test` checks it) |
| `test/` | the bridge test and `fake-claude.mjs`, a stand-in for Claude Code in app checks |
| `docs/` | plans and status: manual modeling, the SolidWorks gap list, agent speed, export |

## Privacy

Everything stays on your machine. The app's tool endpoint listens on 127.0.0.1 only and needs
the token in `~/.cad-markup/desktop.json`. What Claude sees goes to Anthropic
through your own Claude Code login, like any Claude Code session.

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md). AI agents: [AGENTS.md](AGENTS.md).

## License

MIT
