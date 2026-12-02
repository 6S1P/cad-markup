# Contributing

Thanks for helping. The rules are few, and they apply to everyone, maintainers and AI agents
included.

## The rules

1. **`main` always works.** Anything merged into `main` must build, pass the tests, open a model
   and talk to Claude.
2. **Work on a branch, open a pull request.** Never commit straight to `main`. Name branches
   after what they do (`linear-pattern`, `fix-black-view`).
3. **The project lead reviews and merges.** The lead (`charlieliu333`) reviews and merges every
   PR and may merge their own without review.
4. **No force-push to `main`.** Rewriting your own branch before review is fine.
5. **Never commit `data/`** or anything from `~/.cad-markup/` (models, screenshots, the token).
   Don't add models from real projects as test data; the examples in `engine/examples/` are
   made for this.
6. **Small commits.** One idea per commit, with a message that says why.

## Making a change

Toolchain: MSYS2 UCRT64 (see [README.md](README.md#build-from-source-windows-msys2)).

```sh
git switch main && git pull
git switch -c my-change
export PATH=/c/msys64/ucrt64/bin:$PATH
cmake --build engine/build && ctest --test-dir engine/build --output-on-failure
cmake --build app/build
npm install && npm test        # the MCP bridge
app/build/cadmarkup.exe engine/examples/bracket.cad.json --shot out.png --demo
git push -u origin my-change
gh pr create
```

`--shot` saves `out.png` (offscreen render) and `out-screen.png` (the real window) and quits; look
at both, in `--light` and `--dark`, when you change the UI. Set `CAD_MARKUP_PROFILE` to a temp
folder so it doesn't touch your own settings.

In the PR description, say what changed, why, how you tested it, and what you checked by hand.

## Where things are

| Path | What it does |
| --- | --- |
| `app/src/` | the desktop app; its code map is in [app/README.md](app/README.md#code-map) |
| `app/ai/modeling-playbook.md` | rules Claude follows when it edits a model |
| `engine/src/` | the parametric engine; see [engine/README.md](engine/README.md) |
| `engine/tests/` | engine tests (doctest, run by `ctest`) |
| `server.mjs` | MCP bridge: forwards `cad_*` tools from Claude Code sessions to the app |
| `test/smoke.mjs` | bridge test (`npm test`) |
| `test/fake-claude.mjs` | stands in for Claude Code (`CAD_MARKUP_CLAUDE`) |

## Security

The app's tool endpoint (`app/src/relay.cpp`) needs the token from `~/.cad-markup/desktop.json`
and refuses foreign `Origin`s. Keep both for anything you add. Report security problems
privately (see [SECURITY.md](SECURITY.md)).
