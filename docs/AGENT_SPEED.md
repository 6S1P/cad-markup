# Measuring iteration time

Start with the [agent handoff](HANDOFF.md). Measure provider latency, rebuild time,
validation and display separately. A large assembly may spend substantial time in
the kernel even when every relay call is local.

## Current behavior
- Playbook: "Build step by step" section (first edit within one or two tool calls, one feature
  per edit, fixes as visible steps, short progress notes, no re-reading what is in context,
  cad_view only when needed).
- **Show the agent working right away.** Text already streamed; now the status line also
  follows thinking ("Thinking: …") and says "Preparing an edit…" the moment a tool call
  starts streaming, instead of sitting on "Thinking…" while a big cad_edit is written.
- **Measure.** Each turn logs model, total, first text / tool / cad_edit (ms) and tool count to
  `turns.log`; the status line shows "last turn 42 s, first edit 12 s, 7 tools".
- **Short context.** Above 40 parts, the relay sends a compact assembly summary with
  selection, tree scope and limited focused geometry. Use `cad_status` for readiness,
  `cad_read` for missing detail and `cad_view` only for visual decisions.
- **Local feedback.** Change cards and viewer highlights identify edited features.
  App-managed Claude Auto can route edits separately from planning. Desktop-owned
  Codex conversations keep their own model, effort and permissions.
- **Background work.** Keep small edits visible. For external builds, keep the old
  assembly interactive and wait once on `cad_validate`. Avoid polling with repeated
  model summaries. Local history and image display do not initiate provider turns.

## Reproduce a slowdown

1. Use a synthetic fixture, a temporary profile and the same build for comparisons.
   Record whether the linked reference cache is cold or warm. Run timing checks
   separately from heavy compilation.
2. Inspect `turns.log` for local chat timing. Keep personal logs off GitHub.
3. Compare `cad_status` fields `ms` and `reused` with the [CLI report](../engine/README.md#cli).
   The CLI's `mates_ms` is included in `rebuild_ms`. Exporting a motion sweep adds
   work to the export phase.
4. Use the [app test commands](../app/README.md#checking-the-ui-without-clicking) and
   `edit_large_model` CTest case for rebuild counts, dropped previews and display work.
   Record end-to-end wall time separately from solve time.
5. Profile validation, remeshing and display before changing them. Preserve geometry
   checks and test invalid candidates as well as the fast path.
