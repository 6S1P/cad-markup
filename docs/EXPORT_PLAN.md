# Plan: native CAD export with feature tree (build later)

Goal: export a part to NX (.prt), SolidWorks (.sldprt) and Fusion as a native part with an
editable feature tree and live parameters, not a dumb STEP solid. STEP AP242 stays the
always-available fallback.

## Architecture
- **The app writes a neutral package**: `part.json` (parameters, datums, sketches with
  constraints and dimensions, ordered features, typed stable references, and a check
  fingerprint after every feature: volume, area, center of mass, bounding box, face counts by
  type) plus `part.step` as the reference geometry.
- **One small deterministic plugin per CAD** rebuilds the part from `part.json` with that CAD's
  API. Plain code, no AI inside the CAD.
  - NX: NX Open (C#). Start as a journal, later a ribbon add-in or `run_journal.exe` batch.
  - SolidWorks: C# add-in via the SolidWorks API.
  - Fusion: Python add-in.
  - SolidWorks and NX share one .NET library (JSON, reference resolution, checks).
- **Shared feature vocabulary** that all three support: sketch, extrude, revolve, hole, thread,
  fillet, chamfer, shell, draft, linear/circular pattern, mirror, sweep, loft, datums. A
  mapping table per target. A stage that can't be mapped comes over as an imported body.
- Parameters become NX expressions / SolidWorks global variables / Fusion user parameters.

## Models that export cleanly (enforced in the app)
- Agent modeling rules (see `app/ai/modeling-playbook.md`): reference the origin, base planes
  and parameter-driven datums; fully constrained sketches; intent features (Hole, Pattern,
  Mirror); fillets and chamfers last; never reference fillet-made topology; name everything.
- Reference linter: score every reference after each edit and flag fragile ones.
- Rebuild stress test: wiggle key parameters (±20 %) and check the model still rebuilds.

## Validation is a loop, not a line
1. Plugin builds one feature, compares with that feature's fingerprint from `part.json`.
2. Mismatch: try code fixes (other edge-matching rule, rebuild the feature).
3. Still failing: stop and write `report.json` (which feature, why) back to the app.
4. The app's agent fixes the model (more stable reference, simpler feature) and re-exports.
5. Repeat until every check passes, then save the native file.

Final checks: surface deviation (sample points both ways, computed in our engine so the same
code checks all targets), tree check (feature types, names, expressions, sketches fully
constrained), and a flex test (change a few parameters in both, compare again).

## Speed
- Keep the CAD session warm; don't start NX per export. Display updates off during the build.
- Cheap per-feature checks; surface deviation and flex test only at the end or on failure.
- On failure resume from the last good feature instead of rebuilding everything.
- Code fixes before an AI round trip; catch problems in the app first.
- Run parts / flex variants in parallel where licenses allow.

## Order
1. Shared core: schema, vocabulary, linter, stress test, verification harness.
2. Fusion replayer (easiest to test).
3. SolidWorks replayer + shared .NET library.
4. NX replayer (needs NX access).
