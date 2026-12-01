# CAD Markup desktop app

A standalone Windows CAD app: the parametric engine (`engine/`), an OpenCascade 3D view,
the feature tree, and Claude in a chat sidebar. It opens and works without Claude, a
terminal or a browser.

## The AI: the app is a relay (no API key)
The app doesn't call a model API. It serves its engine as MCP tools on
`http://127.0.0.1:4330/mcp` (token required; details in `~/.cad-markup/desktop.json`).
Claude Code sessions use those tools; what you type in the sidebar goes to them.

- **+ New** starts a Claude Code session for you (`claude -p`, your own Claude login). Its
  only tools are the CAD tools. It's a normal saved session: **⋯** shows the
  `claude --resume <id>` command to continue it in a terminal. If Claude Code isn't
  logged in yet, run `claude` once and type `/login`.
- **A session you already have:** if it has the CAD Markup MCP server (`server.mjs`), it
  already has the `cad_*` tools while the app is open. Say *"listen to the CAD app"* in it,
  and it shows up in the sidebar.

Tools: `cad_listen`, `cad_reply` (chat), `cad_read` (summary / document / feature /
playbook), `cad_edit` (document operations; rebuilds and returns errors), `cad_select`
(test a selector), `cad_view` (image of the 3D view), `cad_export_step`.

Every AI edit goes through the same undo stack as yours, grouped per message. The chat
shows a change card (click a line to select it, ↶ to undo just that line), changed
features get a badge in the tree, and the view flashes added (green) / changed (blue)
faces, plus a red ghost where material was removed.

The modeling rules the AI follows are in `ai/modeling-playbook.md` (also meant to ship
as a skill and in the MCP server later).

## Use
- Mouse: middle-drag rotates about the point under the cursor, Ctrl+middle or right-drag
  pans, wheel zooms at the cursor, left-click picks a face/edge (its feature is selected
  in the tree). Ctrl+1–8 standard views, F fit, X x-ray; Section and Edges in View.
- Tree: double-click to rename, drag to reorder (the engine refuses impossible orders),
  right-click for suppress / roll back / delete. Properties: edit any value (numbers or
  expressions like `w/2 + 3`). Errors show the engine's suggestion with an *Apply* button.
- File: New / Open / Save / Save As / recent files, Export STEP. Autosave every 30 s;
  after a crash the app offers to recover.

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
needs, ~270 MB) and, if [Inno Setup](https://jrsoftware.org/isinfo.php) is installed
(`winget install JRSoftware.InnoSetup`), `app/dist/CADMarkup-Setup.exe` with a Start menu
entry, a desktop icon and the app icon.

**Files:** Windows chooses programs by the last extension, so `model.cad.json` is a `.json`
file to Windows. The installer adds CAD Markup to *Open with* for `.json` rather than
taking over all JSON files; the app also opens a file passed on the command line.

## Code map
| file | what |
|---|---|
| `src/appmodel.*` | document + undo history (`engine/src/docops.h`), rebuilds on a worker thread |
| `src/viewer.*` | OpenCascade view in a Qt widget, picking, highlights, change flashes |
| `src/panels.*` | feature tree, properties, parameters |
| `src/mainwindow.*` | window, menus, files, autosave/recovery, theme |
| `src/relay.*` | the MCP endpoint and the CAD tools |
| `src/claudeprocess.*` | Claude Code sessions started by the app |
| `src/chatpanel.*` | the chat sidebar, change cards |
| `ai/modeling-playbook.md` | rules for the AI |
