# Instructions for AI agents (Codex, Claude Code, others)

You are working on CAD Markup: a local three.js markup app plus an MCP server (`server.mjs`)
that delivers the user's markup to agent sessions. Read `README.md` for what it does and
`CONTRIBUTING.md` for the full rules. The rules that matter most for you:

- **`main` always works.** Never commit to `main` directly. Create a branch, commit there, and
  open a pull request.
- **The project lead reviews everyone else's PRs.** The lead (`charlieliu333`) may merge their own
  PRs without review. Every other PR, including other maintainers', is reviewed and merged by the
  lead. Never merge unless your person asks you to, and only if the rule allows it for them.
- **Never force-push to `main`.** Never rewrite history others have pulled.
- **Never commit `data/`** or anything from `~/.cad-markup/` (CAD models, screenshots, the hub
  token), and never add models from real projects as test data. `test/demo.mjs` generates one.
- **Small commits**, each with a message that says why.
- Run `npm test` before opening or updating a PR, and say in the PR what you ran and what you
  checked by hand in the app.

## Working on the code

- `server.mjs` is both the MCP stdio server and the HTTP hub. Logs go to stderr only (stdout is
  the MCP channel).
- Every hub endpoint except static files requires the per-start token (`x-cad-markup-token`
  header or `?token=`) and refuses foreign `Origin`s. New endpoints must keep that; add a test
  case in `test/smoke.mjs`.
- `npm test` uses port 4399 and a temp data folder, so it's safe while the user's own hub runs
  on 4317. Don't kill processes on 4317: that is the user's live app.
- The app has no build step: plain ES modules in `public/`, three.js served from `node_modules`.
- `window.__cadmarkup` in the app exposes state for debugging.
