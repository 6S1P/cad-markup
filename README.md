# CAD Markup

**Point to a feature in 3D, describe a change, and review the rebuilt part.** CAD Markup is a
Windows CAD app for rapid prototyping with Codex Desktop or Claude Code. The agent edits
the same parametric feature tree you see in the app. You can inspect the sketches, change
a dimension by hand, or send another marked-up view in the same conversation.

[Download for Windows](https://github.com/6S1P/cad-markup/releases) ·
[User guide](app/README.md) · [Agent handoff](docs/HANDOFF.md) ·
[Modeling playbook](app/ai/modeling-playbook.md) · [Build from source](#build-from-source-windows-msys2)

![Markup on Windows showing an editable bracket, its eight features and four numbered annotations beside the chat](docs/images/markup-bracket.png)

## Try your first edit

1. **Install Markup.** On [GitHub Releases](https://github.com/6S1P/cad-markup/releases),
   open the newest dev pre-release and run `CADMarkup-dev-Setup.exe`. Sign in to Codex
   Desktop or Claude Code on the same Windows account. [How updates work](app/README.md#releases-and-updates-velopack)
2. **Open a part.** Download the [example bracket](engine/examples/bracket.cad.json)
   using GitHub’s **Download raw file** button. Open the saved `.cad.json` file in Markup.
3. **Choose a conversation.** Use the folder button beside the chat title to reopen a
   local Codex or Claude Code conversation, or **+** to start one. You can leave the
   same thread open in Codex Desktop.
4. **Pin the upright wall.** Add a note like the one below and press **Send**.

   > Make the upright wall 3 mm thick. Keep the base at 5 mm and give the wall its own
   > thickness parameter. Keep the M3 holes and check that the bracket rebuilds.

5. **Check the result.** The example starts with both extrusions driven by `t`.
   Expand **Design Parameters** and double-click **Upright wall**. Confirm that its new
   driver can change independently of **Base plate**. [Editing dimensions and features](app/README.md#editing-features)

## Iterate with Codex Desktop

Leave the assembly open in Markup while you work in Desktop. Use pins, strokes,
arrows and measurements to tell the agent exactly which geometry you mean.

| When you want to… | What to do |
| --- | --- |
| Continue the last edit | Markup reopens the last chat that successfully edited or published the file when it knows the thread ID. For older files, choose the chat with the folder button. An active turn or unsent draft takes priority. |
| Guide an active turn | When Markup runs a Codex turn, **Enter** steers and **Ctrl+Enter** queues. Messages for a turn running in Desktop queue there. |
| Try another version of R23 | Ask for another iteration in a separate folder, keeping R23 in the filename. The title shows the revision. Advance to R24 when you decide. |
| Review a long rebuild | Ask the agent to stage the candidate. The current assembly stays live during checks. Markup switches automatically when the document is clean and preserves the camera and surviving part visibility. Edits, unsent marks and active studies can hold the switch. |
| Undo a visibility change | Undo a hide, isolate or transparency change without rebuilding the solid. Opening another document resets undo history. |
| Model by hand | Choose **View → Show all modeling tools** for sketches, extrudes, patterns, assemblies, drawings and other manual commands. |

See the [Desktop assembly workflow](app/README.md#desktop-assembly-workflow) for
validation settings and the [chat guide](app/README.md#the-ai-the-app-is-a-relay-no-api-key)
for saved history, images, provider settings and queue behavior.

## Evaluate and prototype

- **Assemblies.** Group parts into subassemblies, reuse instances and constrain them with mates.
  Import a [KiCad board](app/README.md#kicad-boards) to design around its components and
  refresh its geometry when the board changes.
- **Motion and clearances.** Stage a sweep to check specified part pairs at sampled
  positions. Replay the frames in **Assembly → Motion Study**. The [engine CLI](engine/README.md#cli)
  can also export part poses with `--mesh` and `--motion`.
- **Flexible bodies.** Ask the agent to configure the flexible parts, materials, supports,
  loads and fixed stops in `design.fea`. Open the [impact example](app/tests/impact.cad.json)
  and choose **Evaluate → Live FEA** to try it without selecting individual parts.
  The [coupled preview](app/README.md#coupled-3d-impact-preview) uses experimental
  small-deformation, frictionless contact. A [single-plate study](app/README.md#live-plate-fea)
  is available separately.
- **3D printing.** Right-click one part and choose **Open in Bambu Studio**, or ask
  the agent to open it by name. Markup hands off a temporary STL in millimetres.
  You choose orientation, settings, slicing and printing in [Bambu Studio](app/README.md#open-in-bambu-studio).
- **CAD handoff.** Keep the `.cad.json` file and its linked inputs for editable features,
  parameters and mates. Export STEP for geometry exchange. [Native NX 2606 reconstruction](docs/EXPORT_PLAN.md)
  with editable sketches, expressions, features and assembly constraints is planned.

## Start here as an agent

Read [AGENTS.md](AGENTS.md) and the [handoff guide](docs/HANDOFF.md) before working
on the app. For design edits, follow the [modeling playbook](app/ai/modeling-playbook.md).
Confirm the running window and open file before making changes. A source checkout and
the installed app can be different versions.

| Task | Tools |
| --- | --- |
| Identify the model | Start with `cad_status`. Read the file, version and blockers. Request details with `cad_read`, `cad_select` or `cad_view` only as needed. |
| Edit the open part | Use `cad_edit` for related changes and check the rebuild result. Use `cad_flex` to exercise parameter ranges. |
| Prepare a large change | Call `cad_stage` with the candidate `path`, the open file as `base`, and the `version` from `cad_status`. Supply the editor’s `threadId` when known. Wait once with `cad_validate` using the returned job in the same session. Confirm the state is `published`. |
| Run extra checks first | Stage with `publish:false`, check the candidate, then use `cad_publish`. Preserve unsaved work and restage changed inputs. |
| Hand off a part | Use `cad_open_bambu` with its exact part ID or `cad_export_step` for geometry exchange. |

### Connect an existing Claude Code session

With Node.js installed, run this command once to register the [MCP bridge](server.mjs).

```sh
claude mcp add --scope user cad-markup -- npx -y github:6S1P/cad-markup
```

Open Markup and say *“listen to the CAD app”* in that session. The bridge forwards
`cad_listen`, `cad_reply`, `cad_save`, `cad_open` and the tools above to the local app.

## Build from source (Windows, MSYS2)

Run these commands from the repository root in an **MSYS2 UCRT64** shell with
Node.js and npm on PATH. The temporary profile keeps test windows separate from
your installed app.

```bash
export PATH=/c/msys64/ucrt64/bin:$PATH
pacman -S --needed mingw-w64-ucrt-x86_64-{gcc,cmake,ninja,opencascade,nlohmann-json,eigen3,doctest,qt6-base,qt6-httpserver,qt6-tools,qt6-svg}
cmake -S engine -B engine/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build engine/build -j 2
ctest --test-dir engine/build --output-on-failure
cmake -S app -B app/build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCADMARKUP_TESTS=ON
cmake --build app/build -j 2
npm ci && npm test
export CAD_MARKUP_PROFILE="$(cygpath -w "$(mktemp -d)")"
ctest --test-dir app/build --output-on-failure
node test/revision.mjs && node test/bambu.mjs
app/build/cadmarkup.exe engine/examples/bracket.cad.json
unset CAD_MARKUP_PROFILE
```

Use the [desktop code map](app/README.md#code-map) to find the Qt 6 UI, relay and provider code.
The [engine guide](engine/README.md) covers C++17, OpenCascade, the file format, selectors
and Linux builds. See [deployment](app/README.md#build-windows-msys2) for packaging and
[Contributing](CONTRIBUTING.md) for the PR checklist.

## Privacy

The CAD relay listens on `127.0.0.1` and requires a local token. Keep
`~/.cad-markup/desktop.json` private. Messages, model summaries, included images
and tool results can enter the selected provider’s saved history. Switching providers
shares recent conversation text from the Markup session. See [Security](SECURITY.md).

## License

[MIT](LICENSE)
