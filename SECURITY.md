# Security

CAD Markup runs a local web server on `127.0.0.1` that any page in your browser can reach, so it
guards every request with a per-start token and same-origin checks (see "Privacy and security"
in the README).

If you find a way around that, or any other security problem, please report it privately through
[GitHub's private vulnerability reporting](https://github.com/6S1P/cad-markup/security/advisories/new)
rather than in a public issue. We'll reply as soon as we can.
