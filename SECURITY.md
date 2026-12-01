# Security

The CAD Markup desktop app serves its CAD tools on `127.0.0.1` only. Every request needs the
token stored in `~/.cad-markup/desktop.json`, and requests from web pages on other origins are
refused (any page in your browser can reach localhost, so both checks matter). The MCP bridge
(`server.mjs`) reads that file and only talks to `127.0.0.1`.

If you find a way around that, or any other security problem, please report it privately through
[GitHub's private vulnerability reporting](https://github.com/6S1P/cad-markup/security/advisories/new)
rather than in a public issue. We'll reply as soon as we can.
