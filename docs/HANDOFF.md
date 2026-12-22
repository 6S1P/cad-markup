# CAD Markup agent handoff

CAD Markup is a Windows prototype design tool. The user can keep Codex Desktop open,
review a live assembly in Markup, point at a feature and iterate in the same conversation.
Claude Code is also supported. The durable design is the parametric `.cad.json` tree plus
its linked files. Keep names, constraints, drivers, datums and mates meaningful enough
for the next person to edit. Start with [repository rules](../AGENTS.md) for app changes
or the [modeling playbook](../app/ai/modeling-playbook.md) for part changes.

## Establish what is running

1. For source work, inspect `git status --short --branch`, `git worktree list` and
   `git fetch origin`. Compare with `origin/main`. A local branch called main can be stale.
   Preserve unrelated work and start a new branch for each change.
2. For model work, confirm the active file, revision label and agent thread. The title
   shows a filename revision like R23. The relay's `version` is an edit counter.
   The JSON document format also has its own version. **Never substitute one for another.**
3. Check the actual running executable. A local build under `app/build`, an unpacked
   deployment and a Velopack installation can differ. In PowerShell use
   `Get-Process CADMarkup | Select-Object Id,Path,MainWindowTitle`.
   Keep user models, settings, screenshots, transcripts and relay credentials out of Git.

## Work a change from Desktop

When an existing Codex chat is open in Desktop, open the same chat through the folder
button in Markup. A message sent from Markup supplies the PowerShell command with the
correct executable, window PID and Markup chat UUID. Keep those arguments together.
For example, with the three values from that message in variables, run

```powershell
'{}' | & $exe --cad-call $windowPid $chatUuid cad_status | Out-String
'{"what":"playbook"}' | & $exe --cad-call $windowPid $chatUuid cad_read | Out-String
```

Use `tools` as the last argument for schemas. The client reads the token locally.
Never paste `desktop.json` into a chat. A restarted window requires a fresh command.
When MCP tools are already connected, call them directly. Use the existing summary
for small `cad_edit` operations and inspect specific features with `cad_read` as needed.
Request a view only if the visual result matters.

### Example of a large revision

Suppose `cad_status` reports file `C:/design/i01/Case R23.cad.json` and version 17.
Put the next build in a separate folder, preserving all dependencies of the open
file. Keep R23 until asked to advance. Preserve IDs for parts and features that survive.

| Tool | Illustrative arguments | What to check |
| --- | --- | --- |
| `cad_status` | `{}` | Read file, version, ready, busy, dirty and blocker. |
| `cad_stage` | `{"base":"C:/design/i01/Case R23.cad.json","version":17,"path":"C:/design/i02/Case R23.cad.json","publish":false}` | Substitute actual values and retain the returned job. |
| `cad_validate` | `{"job":"<returned job>"}` | Wait once in the same relay session. Inspect state, reason, checks and poses. |
| `cad_publish` | `{"job":"<returned job>"}` | After any external checks pass, confirm state `published` and the target file. |

Omit `publish:false` for automatic switching after built-in checks. Explicit validation
covers the configured checks and sampled clearances. Written requirements and external
scripts need separate verification. If held, read the blocker and preserve edits, marks
and active studies. Restage changed inputs or bases. On failure, repair the candidate.
Never force a switch with `cad_open`. Publishing preserves the view and surviving
selections and visibility, then starts a new undo history. Hiding and showing parts
within the document can be undone without changing geometry.

The Markup chat UUID identifies the relay session. A Desktop editor's native `threadId`
identifies the conversation to return to. The CLI and bridge can supply it from
`CODEX_THREAD_ID` on stage or edit. Do not invent an association for older files.
After a successful edit or publish, Markup remembers the editor per file locally.
Active turns and drafts take precedence. See [chat behavior](../app/README.md#the-ai-the-app-is-a-relay-no-api-key)
for steering, queueing, history and provider changes. Check uncertain delivery before retrying.

## What ships and what remains

| Task | Entry point and boundary |
| --- | --- |
| Review and markup | The default ribbon is compact. **View → Show all modeling tools** restores manual tools. |
| Rigid motion | [Desktop validation](../app/README.md#desktop-assembly-workflow) can check pairs and replay sampled frames. [CLI motion](../engine/README.md#cli) exports part frames to a mesh file. |
| Flexibility | Configure `design.fea` before **Evaluate → Live FEA** for [multiple flexible bodies and static stops](../app/README.md#coupled-3d-impact-preview). Experimental small-deformation contact only. Use the separate [plate workflow](../app/README.md#live-plate-fea) for an individual flat part. `cad_flex` tests parameter ranges. |
| Prototyping | [Open in Bambu Studio](../app/README.md#open-in-bambu-studio) sends one rebuilt part by ID or selection. Confirm the part. The user controls orientation, slicing and printing. |
| Native CAD | STEP transfers geometry. [Native NX reconstruction](EXPORT_PLAN.md) with editable sketches, expressions, features and assembly constraints is future work. |

## Change and test the app

Follow [Contributing](../CONTRIBUTING.md) for commands. Use temporary profiles, synthetic
fixtures and fake providers. Check both the render and actual window in light and dark.
Never run integration tests against a personal relay or real printer.

| Concern | Where to look | Check |
| --- | --- | --- |
| Geometry and mate solve | [Engine map](../engine/README.md#code-map) | Engine CTest, including poses, reference caching and transient cases |
| Desktop UI and chat | [App map](../app/README.md#code-map) | App CTest including provider chats, dimensions, examples and large editing |
| MCP forwarding | [server.mjs](../server.mjs) | `npm test` |
| Candidate and conflict handling | [revision.cpp](../app/src/revision.cpp) | `node test/revision.mjs` |
| Single-part handoff | [bambu.cpp](../app/src/bambu.cpp) | `node test/bambu.mjs` uses fake Studio |
| Transient replay | [Synthetic impact](../app/tests/impact.cad.json) | [UI test commands](../app/README.md#checking-the-ui-without-clicking) with `click=live-fea;fea=frame:12;checkpoint=hit` |

Open a PR. Record the exact suites, failures, manual checks and anything untested.
Only the lead merges when explicitly authorized. For an app or engine change,
verify the [Release workflow](https://github.com/6S1P/cad-markup/actions/workflows/release.yml)
ran on the merged SHA and published the matching dev tag. Check the [installed channel
and restart](../app/README.md#releases-and-updates-velopack) separately. Preserve live
work, verify the installed version and reopen the intended document. A green build alone
does not establish which executable is running.
