# Native CAD reconstruction roadmap

## Available today

- [Open in Bambu Studio](../app/README.md#open-in-bambu-studio) hands off a single
  part as a local STL in millimetres. Orientation, slicing and printing stay in Studio.
- STEP carries geometry. The editable source remains the Markup design and its dependencies.
- Native CAD reconstruction is a proposal. There is no shipping NX writer or NX test result.

## First target for native reconstruction

Prioritize NX 2606. An agent should plan and verify the rebuild. An NX Open journal
(a script run inside NX) would create native features and constraints. Confirm access
to an authorized NX installation and the site's automation policy before testing.
Use a synthetic assembly first. Reopen it in NX, change one controlling dimension
and one mate driver, regenerate, then compare the geometry and placements. Keep the
expressions, datums, constrained sketches, named features, instances and assembly
constraints editable. Simulation transfer is outside this milestone.

The later targets are SolidWorks and Fusion. The architecture below is proposed.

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
  mapping table per target. Report unsupported stages explicitly. A geometry fallback needs user agreement and must be marked as such.
- Parameters become NX expressions / SolidWorks global variables / Fusion user parameters.

## Design guidelines for reconstruction
- Agent modeling rules (see `app/ai/modeling-playbook.md`): reference the origin, base planes
  and parameter-driven datums; fully constrained sketches; intent features (Hole, Pattern,
  Mirror); fillets and chamfers last; never reference fillet-made topology; name everything.
- Reference linter: score every reference after each edit and flag fragile ones.
- Rebuild stress test: wiggle key parameters (±20 %) and check the model still rebuilds.

## Proposed validation cycle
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
2. NX 2606 journal for one part, then a constrained assembly and regeneration checks.
3. SolidWorks replayer and shared .NET library.
4. Fusion replayer.
