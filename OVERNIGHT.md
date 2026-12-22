# Overnight run (2026-12-01)

> Archived implementation log. The branch and tasks below describe an earlier release.
> Start with [the current handoff](docs/HANDOFF.md) for development and installation.

All nine items have a merged PR into `m2-desktop`. Each was built and tested with engine
ctest, app ctest and `npm test`, and checked in `-screen.png` screenshots. Nothing was
committed or pushed to `main`, and #7 (`m2-desktop` into `main`) is still open for you.

| # | item | PR | status |
|---|---|---|---|
| 1 | Desktop-only repo: web app removed, `server.mjs` is the cad_* bridge, docs rewritten | [#11](https://github.com/6S1P/cad-markup/pull/11) | done |
| 2 | Installer: `deploy.sh` checks the folder runs without MSYS2 and refuses to delete a running copy; `DIST=` | [#12](https://github.com/6S1P/cad-markup/pull/12) | done; setup.exe not built (Inno Setup isn't installed) |
| 3 | App tests: `test_markup` (describe), `test_shot` (examples with `--shot --demo`), meshes doc op | [#13](https://github.com/6S1P/cad-markup/pull/13) | done |
| 4 | Engine: `linear_pattern`, `circular_pattern`, `mirror` with selectors, errors, docs, playbook, flange example | [#14](https://github.com/6S1P/cad-markup/pull/14) | partial: sweep, loft and draft not started |
| 5 | Sketchbook: 2D sheets in mm (line, rect, circle, arc, dimension, note) in the tree, sent to Claude | [#15](https://github.com/6S1P/cad-markup/pull/15) | done |
| 6 | Mark editing: drag badges, Ctrl+Z marks, zoom from chat rows, sent marks shown again | [#16](https://github.com/6S1P/cad-markup/pull/16) | done |
| 7 | Feature references: "#3" in replies links to and selects feature #3 | [#17](https://github.com/6S1P/cad-markup/pull/17) | done |
| 8 | Assemblies: `parts` (own features, placed with at/rotate), tree rows, move/turn dialog | [#18](https://github.com/6S1P/cad-markup/pull/18) | done (simple: no mates) |
| 9 | Speed and feel: Claude Code starts when a chat opens; per-chat model; progress line | [#19](https://github.com/6S1P/cad-markup/pull/19) | done |

## What you need to do
- Review and merge #7 (`m2-desktop` into `main`).
- Install Inno Setup once, then build the installer:
  `winget install JRSoftware.InnoSetup`, then `bash app/deploy.sh` (close the installed app if it
  runs from `app/dist` first; the script now refuses otherwise).
- Try a real Claude session. Everything here was tested with `test/fake-claude.mjs`, never with
  real Claude Code. Worth checking:
  - Starting a chat early (item 9) with real `claude -p --session-id`: this assumes Claude Code
    accepts the session id before the first message and resumes cleanly after a model change.
  - Claude using patterns, mirror, parts and sheets from the playbook.

## Known issues / left for later
- Engine: sweep, loft and draft not started. Patterns can't repeat fillets, chamfers or shells
  (pattern the source, then fillet the pattern; the error says so).
- Assemblies: no mates, no per-part colors, parts never cut each other. Dragging a feature onto
  a part row doesn't reassign it (use right-click → Move to part…).
- Sketchbook: entities can't be dragged to edit (select + Delete + redraw); no constraints.
  Sessions joined through the bridge get only the first image of a message.
- The Windows title bar stays light in the dark theme.
- The Move-part and Move-to-part dialogs were only checked through the doc ops behind them, not
  clicked by hand.

## Screenshots (the real window, `-screen.png`)
In `C:\Users\Charlieee\Desktop\CADSketch\.claude\worktrees\overnight-shots\` (git-ignored):
- `nomsys-screen.png`: the deployed app running with only Windows on PATH (item 2)
- `knob-screen.png`: demo marks on the knob, dark (item 3)
- `flange-screen.png`: bolt circle + mirrored tab (item 4)
- `sheet-screen.png`, `sheetd-screen.png`: a Sketchbook sheet, light; dark, sent to Claude (item 5)
- `edit-screen.png`: a sent message's marks shown again, zoomed to #1 (item 6)
- `link-screen.png`: "#4" link selected "Upright wall" (item 7)
- `asm-screen.png`: box and lid as two parts (item 8)
- `progress-screen.png`: "Editing #4 "Upright wall"… 4 s · Sonnet" (item 9)
