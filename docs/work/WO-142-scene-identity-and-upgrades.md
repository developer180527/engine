---
status: plan
id: WO-142
title: Canonical scene files — only what was authored, in a stable order, a resave that changes nothing; renames without migrations, and a rule for keeping old formats
program: providers
priority: P1
size: M
state: active
claimed: 2026-12-19
owner: claude
depends: []
contracts: [scene-service]
touches:
  - src/scene/
  - src/project/
  - tests/fixtures/scenes/
  - docs/process/decisions/DR-0034-old-data-migrates.md
source: research 2026-12-08 (Unity's FormerlySerializedAs and HideFlags.DontSave, and its YAML merge keyed on fileID; Unreal's custom versions and One File Per Actor; Blender's do_versions, DNA renames and two-year retirement; O3DE's per-class converters)
---
## Why
Most of the upgrade machinery exists: DR-0034 (old data migrates; unknown components are kept and saved back unchanged, which Unity does not do), a revision and migrations per component (`component_schema.h`, `"$rev"`), prefab part ids derived from the instance (`prefab::partId`), asset references as UUID plus path, fixtures that `scene_schema_test` reads. Asset identity itself is WO-144.

What is missing is a scene file that changes only when the user changes something. On 2026-12-08 a resave of `town_square.scene` with no edit gave Zombie Spawns new ids (made by `level.cpp`, and saved because only `DemoGrid` is skipped) and moved two bodies by 0.003 m. Entities are written in flecs's table order, so adding a component to one can reorder the file. Floats are written widened to double (`0.11999999731779099` for 0.12). Every such change is a noisy diff and a false merge conflict. A renamed field or key needs a migration where Unity needs one attribute; the file's `"version": 1` is never read; nothing says when an old format may stop loading.

## Done when
**Only what was authored**
- [ ] **authored or made, one rule:** an entity made by code that runs again every time the scene loads (`level.cpp`'s Zombie Spawns, `DemoGrid`, a kit's `on_world_start`) is marked as made and never saved (Unity's `DontSave`, Unreal's transient); an entity an editor tool places once is authored and saved like a hand-placed one (WO-137), with an id that does not change when it is placed again
- [x] the mark is a flag on the entity, set by the API that creates it (made by default from game code, authored from `eng_editor.h`), not a list of names; the inspector shows it
- [ ] the 0.003 m found: what moves a body outside Play, fixed, and the save never writes a value a simulation produced

**Canonical**
- [x] entities written sorted by id, parents before children; components and fields in a fixed order; floats in the shortest form that reads back to the same bits (`std::to_chars`)
- [x] **a resave changes nothing:** every committed scene, prefab and `project.json` loaded and saved gives identical bytes, a test over the repository's samples
- [x] the file's `"version"` names the file's own layout (order, float form), read on load; component revisions stay per component

**Upgrades**
- [ ] **renames:** a component schema lists the field names and keys it was saved under before (Unity's `FormerlySerializedAs`); a rename needs no migration
- [ ] **the corpus is a rule:** a change to a schema's revision, the file layout or the prefab format adds a fixture under `tests/fixtures/scenes/`, checked by the doctor; a whole sample project is kept as a fixture too
- [ ] **retirement written into DR-0034:** how long a migration is kept and what converts after (Blender keeps two years, then its last LTS converts), or that it is kept for ever, with the reason

**Merging**
- [ ] a git merge driver for scenes keyed by entity id, then component, then field (Unity's Smart Merge, which works only because fileIDs are stable); two edits to different entities of one scene merge with no conflict, a test
- [ ] one file per entity (Unreal's One File Per Actor, painful outside Perforce) measured against the driver on a large scene, and the choice recorded

## Contract
Nothing: a scene saved today loads unchanged; its first save in the new order is its last large diff.

## Not in scope
Asset identity (WO-144). Binary scene formats (the cooked file stays the cooker's).

## Log
- 2026-12-19 slice 1. Measured first: `town_square.scene` opened in the editor and saved with no edit was already the same bytes (the 12-08 noise was the export rebuilding the town). It was not canonical: entities in table order, 103 widened floats. Now layout 2 (`SceneSerializer::kFileVersion`, read on load): sorted by id, each after its parent (`canonicalOrder`); floats through `jsonread::savedFloat` (snprintf and strtod: a double's from_chars needs macOS 26), 200 000 bit patterns read back exact. Keys were already sorted (nlohmann's map). `scene_resave_test` resaves every committed sample scene; the town recommitted in layout 2, its last large diff. Fixtures by the corpus rule: layout 1's kept, `every_component.v2.*` added, layout 1 must save as exactly its twin. Found: the navigation bake and its stale hash took static bodies in world order, so an unchanged scene loaded in another order read as stale; now ordered by their own geometry (takes unchanged). `last_rotor_export_town --check` compared entities by position; now by name and place. Not yet: `project.json` (rewritten whole by its save), the authored mark, renames, the merge driver.
- 2026-12-19 slice 2, `project.json`. `ProjectContext::save` wrote every key it owns from defaults (a resave added `providers`, dropped a kit's keys it does not read). Now it reads the file again, writes only the keys whose meaning changed, in place (`ordered_json`, the file's order), and with none it does not touch the file. A hand-formatted file is reformatted at its first edit, values and order kept, as a scene's first layout-2 save is. `scene_resave_test`: every sample's `project.json` saved with no edit is untouched (always writing fails it), an edit keeps the other keys, the next edit changes only its own lines. No prefab file is committed; a prefab's entities go through the same float writer.
- 2026-12-19 slice 3, the mark. `Made` (`components/made.h`), a tag: not saved, not copied into a Play snapshot, nor anything under it; not hashed, so takes replay unchanged. Set by where the C API creates, not by which function: `engCreateEntity`, `engCloneEntity`, `engSpawnPrefab` (and Lua's) mark what they make in a world that simulates (the session's id sequence, which already told them apart); in the editor's world they make authored entities, so an editor tool needs no call of its own in `eng_editor.h`. The first cut marked every C API entity: four tests that place an area through the C API, as an editor tool will, lost it at Play. The demo grid is made; the inspector says "Made by code: not saved". `last_rotor_export_town` takes the mark off the town it keeps. `scene_made_test`; never marking and always marking each fail it. Open in the first item: an editor tool's entity keeping its id when placed again (WO-137's generator).
