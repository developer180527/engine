---
status: plan
id: WO-142
title: Scenes keep their identity and upgrade — ids given once, a resave changes nothing, a version per component, every old format still loads
program: providers
priority: P1
size: M
state: todo
depends: []
contracts: [prefab-format, scene-service]
touches:
  - src/scene/
  - src/project/
  - docs/contracts/prefab-format.md
  - tests/fixtures/
source: research 2026-12-08 (Unity's guid+fileID and FormerlySerializedAs, Unreal's custom versions per subsystem and its path-reference redirectors, Godot 4's uid:// retrofit, UE5's one file per actor)
---
## Why
Saved projects are the part users cannot recover if we get it wrong. Scenes carry one `"version": 1` for the whole file, so a kit that changes its component has no way to upgrade old scenes. Ids are not reliably stable: on 2026-12-08 a resave of `town_square.scene` with no edits gave a Zombie Spawn a new id (it is made by `level.cpp` at run time) and moved two bodies by 0.003 m. Every engine that referenced assets by path regretted it (Unreal's redirectors; Godot added `uid://` in 4.0); Unity's guid plus local id has held for fifteen years, and Unreal's per-subsystem versions let a plugin evolve its data without touching anyone else's.

## Done when
- [ ] **Ids given once:** at creation (editor, prefab instance, engine spawn), never at save; what code makes at run time is not written into the scene unless it was authored there
- [ ] **A resave changes nothing:** load and save each sample scene twice with no edit; the bytes are identical; a value the simulation changed is never written back
- [ ] **Versions per component:** the scene header lists each component type's version, engine's, kits' and the game's alike; a type registers upgrade steps n to n+1; an older one is upgraded on load, a newer one refused naming the type and both versions. Prefabs and `project.json` the same
- [ ] **Upgrade corpus:** `tests/fixtures/scenes/` keeps a scene written by every version ever shipped; each loads, upgrades and resaves in CI
- [ ] **References:** an asset by its UUID with a path kept as a hint; a moved or renamed asset breaks nothing; a missing UUID falls back to the hint and says so
- [ ] **Large levels:** one file per entity measured against one file per scene (a two-person edit merged by git), and the choice recorded as a decision

## Contract
Nothing: today's scenes load unchanged, as version 1 of every component they hold.

## Not in scope
Binary scene formats (the cooked `.cooked` file stays the cooker's).
