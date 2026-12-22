# Security

The CAD Markup desktop app serves its CAD tools on `127.0.0.1` only. Every request needs the
token stored in `~/.cad-markup/desktop.json`, and requests from web pages on other origins are
refused (any page in your browser can reach localhost, so both checks matter). The MCP bridge
(`server.mjs`) reads that file and only talks to `127.0.0.1`.

Keep `desktop.json`, provider session files and real model data out of logs, screenshots
and pull requests. The Desktop `--cad-call` client checks the window PID and reads the token
locally. A shared Codex conversation runs under Desktop's permissions. Review requested
actions there. When testing, set `CAD_MARKUP_PROFILE` to a temporary directory before
launching the app so the test cannot take over the user's connection file. For a
manual test of `server.mjs`, also set `CAD_MARKUP_DESKTOP_FILE` to that test profile's
`desktop.json`. The bridge otherwise reads the connection in the home directory.

Model summaries, images and messages can enter the selected provider's saved history.
Bambu Studio receives a local STL snapshot of the chosen part. Use synthetic designs
for reproductions and a mock slicer for automated tests.

If you find a way around that, or any other security problem, please report it privately through
[GitHub's private vulnerability reporting](https://github.com/6S1P/cad-markup/security/advisories/new)
rather than in a public issue. We'll reply as soon as we can.
