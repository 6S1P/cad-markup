# Assembly tree plan

> Historical design notes. See the [current workflow](HANDOFF.md) and [app guide](../app/README.md)
> before using this list to plan changes. Linked imports also work. Visibility undo is local
> to the active document and resets on a revision switch.

Goal: big assemblies stay findable. The tree follows the assembly structure, copies of a part are
grouped, you can step into one sub-assembly, and a part's own features open in place.

## Decisions
- **One file.** The whole assembly is in one `.cad.json`. Each part is defined once; copies are
  `instance_of` it, so editing the part changes every copy.
- **The tree never changes the 3D view.** Opening, closing or entering a node only changes the tree.
  To hide everything else, the user runs **Isolate**.
- Sub-assemblies can be nested to any depth.

## What already exists (engine + app)
- `parts[].in`: a sub-assembly is a part that other parts sit in (a parent can be a pure group).
  The tree already indents and folds by `in`.
- `parts[].instance_of`: copies share one built solid.
- Parts fold, and their features show under them. Isolate and Show all exist for one part.

So most of the work is in the tree UI plus a couple of file and tool changes.

## Steps
1. **Assembly rows look different.** A part with children and no features of its own shows as an
   assembly (a folder icon with a child count, no P-number badge). Parts keep their P-numbers.
2. **Group copies.** Instances of one part fold under a single row, "Bushing Hinge ×8", inside
   each assembly. Expand it to see the copies, and expand a copy (or the group) to see the part's
   features. Selecting the group row selects all the copies.
3. **Features in place.** Expanding a part at any depth shows its feature tree right there
   (sketches, extrudes...), with the usual edit, rollback and suppress actions. Everything starts
   collapsed, and the tree remembers what is open per file.
4. **Enter a sub-assembly** (double-click or right-click > Open). A breadcrumb shows the path, e.g.
   `Octo55 › Arm › Hinge`, and the tree shows only that sub-assembly's parts, mates and features.
   Clicking a breadcrumb level goes back up. **The 3D view does not change.**
5. **Mates per assembly.** Each assembly row has a Mates folder holding only the mates between its
   own children. The mates still live on each part's placement in the file; this is a view only.
6. **Isolate works on assemblies.** Isolate on an assembly row shows it and all its children.
   Isolate also works on a group of copies. Esc or Show all exits.
7. **Find in the tree.** A filter box above the tree, and clicking a part in the 3D view opens its
   path and scrolls to its row.
8. **Make sub-assemblies from a flat list.** Right-click > "New sub-assembly from selection" sets
   `in`. Also a command to turn identical copies into `instance_of` (by geometry key), and the
   same option when importing STEP or SolidWorks assemblies (keep their hierarchy and copies).
9. **Claude follows the scope.** When a sub-assembly is entered, `cad_read` reports it as the
   current scope and lists only its contents first; `cad_edit` still accepts any id.

## Tests
- Engine `ctest`: nested `in` placement, instances, a cycle in `in` is rejected (mostly exists).
- App UI scripts (`CAD_MARKUP_DEMO_COMMANDS`): fold, enter and exit through the breadcrumb, Isolate
  an assembly, filter, click in the view to reveal a row. Check that the 3D view is unchanged after
  entering.
- Use a synthetic nested hinge with repeated arms to measure tree size and check grouping.

## Order and PRs
- PR 1: steps 1–3 (tree structure, grouping, features in place).
- PR 2: steps 4–6 (enter and breadcrumb, mates per assembly, Isolate on assemblies).
- PR 3: steps 7–9 (filter and reveal, making sub-assemblies and instances, Claude scope).
