# Agent speed: tasks

Problem: after the user sends a prompt, nothing shows on screen for a long time. The engine
is not the bottleneck (it reuses unchanged features and rebuilds on a worker thread). Almost
all the time is model round trips: each tool call is a new request to the model (seconds),
while the app-to-Claude and Claude-to-app legs are local and take milliseconds.

Principle: keep step-by-step edits (each cad_edit is one visible step, like an atomic commit),
but make each step cheap and get the first step on screen fast.

## Done
- Playbook: "Build step by step" section (first edit within one or two tool calls, one feature
  per edit, fixes as visible steps, short progress notes, no re-reading what is in context,
  cad_view only when needed).
- **Show the agent working right away.** Text already streamed; now the status line also
  follows thinking ("Thinking: …") and says "Preparing an edit…" the moment a tool call
  starts streaming, instead of sitting on "Thinking…" while a big cad_edit is written.
- **Measure.** Each turn logs model, total, first text / tool / cad_edit (ms) and tool count to
  `turns.log`; the status line shows "last turn 42 s, first edit 12 s, 7 tools".
- **Summary in every message.** In-app chats get the model summary (what cad_read gives)
  appended to each message at send time, and the system prompt says not to cad_read it again.
  Sessions listening from outside already got it (`Relay::deliver`).

## To do
1. Use `turns.log` from real sessions to pick what to do next (below).
3. **Highlight each step** in the viewer: flash the faces of the feature that just changed.
4. **Steps in the chat**: "Step 3: added 4× M3 holes", each clickable to show that state.
5. **Model per job**: a fast model (Sonnet) for edits and build steps, Opus only for planning
   big new parts; lower thinking effort for small edits.
6. **Smaller prompt for sidebar sessions**: don't load the user's other MCP servers (KiCad has
   200+ tools) unless the message needs them.
8. **Validity check** (`BRepCheck_Analyzer`, `requireValid` in `engine/src/features.cpp`) runs
   after every boolean on the whole body: measure it on big parts; consider checking only the
   final body, or only after fillet/shell.
9. **Re-mesh only changed faces** in the viewer for big models (KiCad boards, imported STEPs).
