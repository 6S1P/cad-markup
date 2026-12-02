# CLAUDE.md

The rules for agents working on this repo are in AGENTS.md (shared with Codex), imported here:

@AGENTS.md

In short: branch + PR, never commit to or force-push `main`, only the project lead merges (their own PRs
need no review; everyone else's, including other maintainers', do), never commit `data/`, small commits, build + `ctest` + `npm test` before a PR.
