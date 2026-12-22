# Instructions for AI agents (Codex, Claude Code, others)

You are working on CAD Markup, a Windows desktop CAD app (Qt 6 + OpenCascade) where the user
marks up a part and Codex or Claude builds it through the app's `cad_*` tools. `app/` is the UI, `engine/`
the parametric `.cad.json` engine, `server.mjs` a small MCP bridge that forwards existing Claude
Code sessions to the app. Read `README.md`, `app/README.md`, `engine/README.md` and
`CONTRIBUTING.md`. Start with [the agent handoff](docs/HANDOFF.md) for the current workflow,
test fixtures, release checks and limitations. Read [the playbook](app/ai/modeling-playbook.md)
before editing a design. The rules that matter most for you:

- **`main` always works.** Never commit to `main` directly. Create a branch, commit there, and
  open a pull request.
- **The project lead reviews everyone else's PRs.** The lead (`6S1P`, formerly `charlieliu333`,
  GitHub user ID `287632169`) may merge their own
  PRs without review. Every other PR, including other maintainers', is reviewed and merged by the
  lead. Never merge unless your person asks you to, and only if the rule allows it for them.
- **Never force-push to `main`.** Never rewrite history others have pulled.
- **Never commit `data/`** or anything from `~/.cad-markup/` (CAD models, screenshots, the token),
  and never add models from real projects as test data.
- **Small commits**, each with a message that says why.
- Before opening or updating a PR: build the engine and the app, run `ctest` (engine) and
  `npm test` (bridge), and say in the PR what you ran and what you checked by hand.

## Working on the code

- Check the working tree, running executable and open document before changes. A checkout,
  locally built EXE and installed release can each be different. Keep live user work intact.
- For a large assembly, start with `cad_status`, then stage an isolated iteration and wait once
  with `cad_validate`. Preserve revision labels and stable IDs. Check the returned state before
  claiming a switch. Do not publish over edits or use a forced open as a fallback.

- Toolchain: MSYS2 UCRT64 (`export PATH=/c/msys64/ucrt64/bin:$PATH`); commands in CONTRIBUTING.md.
- Check the UI without clicking: `app/build/cadmarkup.exe [file] --shot out.png [--demo]
  [--light|--dark]` writes `out.png` and `out-screen.png` (the real window; only it shows
  on-screen bugs). Always set `CAD_MARKUP_PROFILE` to a temp folder; `CAD_MARKUP_CLAUDE=test/fake-claude.mjs`
  stands in for Claude Code and `CAD_MARKUP_DEMO_SEND="text"` sends a message.
- Script UI tests as a person would: `CAD_MARKUP_DEMO_COMMANDS` steps `click=<command>` (the real
  button), `treeclick=<id>`, `viewclick=x,y,z`, `key=Escape`; chain scenarios in one run with
  `reload` and read each `checkpoint=<name>` file (`<shot>-<name>.json`) instead of one launch each.
- The user may be running the installed app and its tool endpoint. Never kill processes you
  didn't start, and don't rebuild `app/dist` while the installed app runs from it.
- The relay (`app/src/relay.cpp`) needs the token and refuses foreign `Origin`s; keep that for
  new endpoints. `server.mjs` logs to stderr only (stdout is the MCP channel).
- OpenCascade: display AIS objects with a real selection mode (not -1) or picking breaks; marker
  images are read bottom-up and drawn as square sprites; the view learns its size only via
  `MustBeResized`.
- Don't rewrite source files with PowerShell `Get-Content`/`Set-Content` (it double-encodes UTF-8).
