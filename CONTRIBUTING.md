# Contributing

Thanks for helping. The rules are few, and they apply to everyone, maintainers and AI agents
included.

## The rules

1. **`main` always works.** Anything merged into `main` must build, pass the tests, open a model
   and work with Codex and Claude Code.
2. **Work on a branch, open a pull request.** Never commit straight to `main`. Name branches
   after what they do (`linear-pattern`, `fix-black-view`).
3. **The project lead reviews and merges.** The lead (`6S1P`, formerly `charlieliu333`,
   GitHub user ID `287632169`) reviews and merges every
   PR and may merge their own without review.
4. **No force-push to `main`.** Rewriting your own branch before review is fine.
5. **Never commit `data/`** or anything from `~/.cad-markup/` (models, screenshots, the token).
   Don't add models from real projects as test data; the examples in `engine/examples/` are
   made for this.
6. **Small commits.** One idea per commit, with a message that says why.

## Making a change

Toolchain: MSYS2 UCRT64 (see [README.md](README.md#build-from-source-windows-msys2)).

```sh
git status --short --branch
git fetch origin
git switch --no-track -c my-change origin/main
export PATH=/c/msys64/ucrt64/bin:$PATH
cmake -S engine -B engine/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build engine/build -j 2 && ctest --test-dir engine/build --output-on-failure
cmake -S app -B app/build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCADMARKUP_TESTS=ON
cmake --build app/build -j 2
npm ci && npm test
export CAD_MARKUP_PROFILE="$(cygpath -w "$(mktemp -d)")"
export CAD_MARKUP_CLAUDE="$(cygpath -w "$PWD/test/fake-claude.mjs")"
ctest --test-dir app/build --output-on-failure
node test/revision.mjs
node test/bambu.mjs
for theme in light dark; do
  app/build/cadmarkup.exe engine/examples/bracket.cad.json --shot "$CAD_MARKUP_PROFILE/$theme.png" --demo "--$theme"
done
# Review and commit the intended files on your branch before publishing.
git push -u origin my-change
gh pr create --draft
```

`--shot` saves `out.png` (offscreen render) and `out-screen.png` (the real window) and quits; look
at both, in `--light` and `--dark`, when you change the UI. Set `CAD_MARKUP_PROFILE` to a temp
folder so it doesn't touch your own settings.

In the PR description, say what changed, why, how you tested it, and what you checked by hand.
See [Agent handoff](docs/HANDOFF.md) for test coverage and how to verify a release.
Unset the test environment variables or start a new shell before opening personal projects.

## Where things are

| Path | What it does |
| --- | --- |
| `app/src/` | the desktop app; its code map is in [app/README.md](app/README.md#code-map) |
| `app/ai/modeling-playbook.md` | design rules for both providers |
| `engine/src/` | the parametric engine; see [engine/README.md](engine/README.md) |
| `engine/tests/` | engine tests (doctest, run by `ctest`) |
| `server.mjs` | MCP bridge: forwards `cad_*` tools from Claude Code sessions to the app |
| `test/smoke.mjs` | bridge test (`npm test`) |
| `test/fake-claude.mjs` | stands in for Claude Code (`CAD_MARKUP_CLAUDE`) |

## Security

The app's tool endpoint (`app/src/relay.cpp`) needs the token from `~/.cad-markup/desktop.json`
and refuses foreign `Origin`s. Keep both for anything you add. Report security problems
privately (see [SECURITY.md](SECURITY.md)).
