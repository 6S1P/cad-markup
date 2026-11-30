# Contributing

Thanks for helping. CAD Markup is small, so the rules are few, and they apply to everyone,
maintainers and AI agents included.

## The rules

1. **`main` always works.** Anything merged into `main` must start, load a model and deliver
   markup. Run `npm test` before you ask for a review.
2. **Work on a branch, open a pull request.** Never commit straight to `main`. Name branches
   after what they do (`section-view-fill`, `fix-hub-takeover`).
3. **The project lead reviews and merges.** The lead (`charlieliu333`) reviews and merges every
   PR and may merge their own without review.
4. **No force-push to `main`.** Rewriting your own branch before review is fine.
5. **Never commit `data/`** (or anything from `~/.cad-markup/`). It holds people's CAD models,
   screenshots and the hub token. It is git-ignored; keep it that way, and don't add test models
   from real projects.
6. **Small commits.** One idea per commit, with a message that says why. Easier to review, easier
   to revert.

## Making a change

```sh
git switch main && git pull
git switch -c my-change
npm install
# ...edit...
npm test          # automated end-to-end check (own port and temp folder; safe while a hub runs)
npm run demo      # try the app by hand with a sample model
git push -u origin my-change
gh pr create      # or open it on GitHub
```

In the PR description, say what changed, why, and how you tested it (what you clicked in the
app, not only `npm test`, if the change touches the UI).

## Where things are

| File | What it does |
| --- | --- |
| `server.mjs` | MCP server (stdio) and the local hub (HTTP on 127.0.0.1) in one file |
| `public/app.js` | The app: loading, tools, marks, sending |
| `public/features.js` | Reference planes, sketches, section view |
| `public/cadcontrols.js` | SolidWorks-style mouse and keyboard view controls |
| `test/smoke.mjs` | End-to-end test (`npm test`) |
| `test/demo.mjs` | Acts as an agent session with a sample model (`npm run demo`) |

## Security

The hub is reachable by any page in the user's browser, so every `/api/*`, `/events` and
`/models/*` request needs the per-start token and a same-origin (or absent) `Origin` header.
Keep it that way for any endpoint you add, and add a case to `test/smoke.mjs`. If you find a
security problem, please report it privately (see [SECURITY.md](SECURITY.md)) rather than in a public issue.
