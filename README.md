# CAD Markup

A Windows CAD app where you **mark up a part and Codex or Claude builds it**. You draw on the 3D
model (numbered pins, strokes, arrows, measurements), write what you want in the chat,
and the assistant edits a parametric feature tree that an OpenCascade engine rebuilds into an
exact solid. Review changes in the tree and on the model. Undo works within the open document.
You can also model by hand with SolidWorks-style tools (sketches with a solver, extrudes,
sweeps, lofts, sheet metal, assemblies with mates, drawings); both ways edit the same feature
tree.

**New to this repository?** Read the [agent handoff](docs/HANDOFF.md) for a worked
Desktop iteration, the test matrix and the difference between source and an installed build.

![CAD Markup: a bracket with numbered marks, the feature tree and the chat](app/screenshot.png)

- **Markup-first.** The screen is the model with markup tools, a numbered feature tree and a
  chat. Every mark gets a number on the model and a row in the chat with its own note.
- **Editable dimensions.** Double-click a feature to see dimensions on the finished part.
  A linked value opens **Modify** with its equation and drivers. Use **Edit Feature** or
  **Edit Sketch** for rollback. [Editing guide](app/README.md#editing-features)
- **Large assembly review.** Keep working in the current view while an agent checks a candidate.
  [Switch when clean](app/README.md#desktop-assembly-workflow) and keep the same revision
  label for as many iterations as needed.
- **Evaluate and prototype.** Preview [coupled flexible bodies](app/README.md#coupled-3d-impact-preview)
  or a single plate. [Open one part in Bambu Studio](app/README.md#open-in-bambu-studio)
  for manual slicing and printing. [Native NX reconstruction](docs/EXPORT_PLAN.md) is planned.
- **Optional manual tools.** A command bar (Features / Sketch / Evaluate / Markup), a
  PropertyManager with live yellow previews, drag handles in the view, a rollback bar,
  configurations, analyses (mass, draft, thickness, interference) and 2D drawings (PDF / DXF).
- **Assemblies.** Several parts in one file: sub-assemblies, instances, mates, part
  parameters, a shared skeleton, revisions, KiCad boards that update live.
- **Real CAD underneath.** The engine (`engine/`) turns a `.cad.json` feature tree into a
  B-rep solid, exports STEP, and explains its errors with suggestions.
- **Your own Codex or Claude Code login.** Choose a model and effort, start a saved
  conversation or reopen one from the provider's local history.

## Install

Choose the desired channel on [GitHub Releases](https://github.com/6S1P/cad-markup/releases)
and run its `CADMarkup-<channel>-Setup.exe`. The **dev** pre-release tracks changes to the desktop
app and engine on `main`. See [updates](app/README.md#releases-and-updates-velopack). Setup adds a
Start menu entry, a desktop icon and *Open with* for `.cad.json` files.

For AI features, sign in to Codex or [Claude Code](https://claude.com/claude-code).
Markup detects the Windows Codex desktop package and CLI installations on PATH.

## Using the chat

Markup starts on **Markup**. Use **Evaluate → Live FEA** to run a configured
study and **View → Show all modeling tools** to reveal the manual modeling
ribbon. For large assemblies, see the [Desktop workflow](app/README.md#desktop-assembly-workflow).

1. Open a part or start a new model.
2. Choose **Provider**, **Model** and **Effort**. Use **+** for a new chat or
   the folder next to the chat title to reopen an existing Codex or Claude Code chat.
   You can leave that chat open in Codex Desktop. Markup queues messages
   for the open session and refreshes the conversation when you switch back.
3. Mark up the model, add notes and press **Send**. The provider saves the
   conversation. Click a line in a change card to select it or ↶ to undo it.
   During a Codex turn run by Markup, press **Enter** to guide the current
   reply or **Ctrl+Enter** to queue a follow-up.

The full guide (chat, modeling by hand, mouse, tree, files) is in
[app/README.md](app/README.md).

### A Claude Code session you already have

Add the bridge once; then any session can work on the model open in the app:

```sh
claude mcp add --scope user cad-markup -- npx -y github:6S1P/cad-markup
```

Say *"listen to the CAD app"* in that session; it shows up in the app's chat and answers
there. The bridge forwards the `cad_*` tools (`cad_listen`, `cad_reply`, `cad_read`,
`cad_edit`, `cad_select`, `cad_view`, `cad_flex`, `cad_export_step`, `cad_save`, `cad_open`,
`cad_status`, `cad_stage`, `cad_validate`, `cad_publish`, `cad_open_bambu`) to the app using the port and
token the app writes to `~/.cad-markup/desktop.json`. If the app isn't open, the tools say so.

## Build from source (Windows, MSYS2)

```sh
C:\msys64\usr\bin\bash.exe -lc "pacman -S --needed --noconfirm mingw-w64-ucrt-x86_64-{gcc,cmake,ninja,opencascade,nlohmann-json,eigen3,doctest,qt6-base,qt6-httpserver,qt6-tools,qt6-svg}"
export PATH=/c/msys64/ucrt64/bin:$PATH
cmake -S engine -B engine/build -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build engine/build -j 2
ctest --test-dir engine/build --output-on-failure
cmake -S app -B app/build -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build app/build -j 2
export CAD_MARKUP_PROFILE="$(cygpath -w "$(mktemp -d)")"
ctest --test-dir app/build --output-on-failure
npm ci && npm test
node test/revision.mjs && node test/bambu.mjs
app/build/cadmarkup.exe engine/examples/bracket.cad.json
unset CAD_MARKUP_PROFILE
```

`bash app/deploy.sh` makes the installable folder and, with Inno Setup, the installer (see
[app/README.md](app/README.md)). Engine details (feature format, selectors, CLI, Linux build)
are in [engine/README.md](engine/README.md).

## Repository layout

| path | what |
|---|---|
| `app/` | the desktop app (Qt 6): view, markup, feature tree, chat, the CAD tools relay |
| `app/ai/modeling-playbook.md` | the modeling rules for Codex and Claude |
| `engine/` | the parametric engine (C++17 + OpenCascade), its CLI, tests and examples |
| `server.mjs` | the MCP bridge for Claude Code sessions you already have (`npm test` checks it) |
| `test/` | bridge, staged revision and Bambu tests, plus fake providers |
| `docs/` | plans and status: manual modeling, the SolidWorks gap list, agent speed, export |

## Privacy

The tool endpoint listens on 127.0.0.1 and requires a local token. Messages,
model summaries, included screenshots and tool results go to the selected
provider under your login and can appear in saved chats. Switching providers
also shares recent conversation text from this Markup session.

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md). AI agents: [AGENTS.md](AGENTS.md).

## License

MIT
