---
status: plan
id: WO-126
title: The editor builds a game's area — pieces, prefabs, triggers and links, nav, an exit to the next area, and Play from there
program: process
priority: P1
size: L
state: todo
depends: [WO-124, WO-125, WO-105]
touches: [src/editor, include/eng, src/runtime, samples/last_rotor]
source: the owner, 2026-12-06 ("the editor is not well established for me to create game levels")
---
## Why
The Last Rotor is many small areas (a tunnel, a school, a street). In each, the player fights zombies and finds the way out: a key for a door, a ladder, a crate to climb, a gap to jump. Each area paces it differently, with tougher zombies, until a base and a helicopter end the game. The areas are the game, laid out by hand and tuned by playing them, but today the level is code (`level.cpp`). The editor (ImGui; WO-105 not started) places, moves, duplicates, undoes and plays a snapshot. It has no prefabs, snapping, trigger volumes, links between entities, nav bake, or exit to the next scene, and a game's behaviour runs in its Play only as a kit (`KitHost`), while The Last Rotor is an executable.

## Done when
In this order; each needs the ones before it.
- [x] **The game in the editor:** The Last Rotor's systems and components run in the editor's Play as a module kit (`last_rotor_kit`), from the same sources its executable builds (`last_rotor_kit_test`). The editor's tools are libgui only (DR-0045), so the steps below follow WO-105. Key, door, ladder and exit join as each is built
- [ ] **Laying out:** grid, angle and surface snapping; duplicate in place and in a row; drop a mesh or prefab where the cursor points
- [ ] **Prefabs:** an entity tree placed many times; an edit to the prefab reaches every copy, and a copy can override fields. A door, a ladder, a key and a zombie spawn first
- [ ] **Triggers and links:** a sensor volume that reports enter and leave through the C API; a component field naming another entity (this key opens that door), picked in the inspector and kept through save, load, duplicate and prefabs
- [ ] **Navigation:** WO-125's editor box (bake, draw, stale mark)
- [ ] **The next area:** an exit names the next scene; reaching it loads that scene, and health, ammunition and kills carry across
- [ ] **Play from here:** start at the editor camera or a chosen spawn; Stop returns to the edit as it was
- [ ] **Proven:** one area (a locked door, its key, a ladder, three spawns, an exit) built in the editor with no new game code; the autoplay test kills, takes the key, opens the door and loads the next area

## Contract
The trigger and link calls in `include/eng/`; in the scene format, what a prefab copy keeps of its own.

## Not in scope
Terrain, foliage, visual scripting, cutscenes, streaming worlds. Puzzle logic stays in the game's code; the editor places and links it.

## Log
- 2026-12-06 step 1: the game is an `eng::module` (`samples/last_rotor/src/module.cpp`), one `Game` per world. At a world's start it reads `rotor.PlayerSpawn` and `rotor.ZombieSpawn` markers (saved with a scene). A world with none gets the code-built town square, which places the same markers. Then it bakes the nav mesh, spawns the player and zombies, and adds the systems. `sample_last_rotor` links it in (`EngineOptions::modules`, new); `last_rotor_kit` is the same sources as a shared library for a project's `"kits"`. `last_rotor_kit_test` plays it as the editor does: a snapshot Play builds the town, Play again leaves one of everything, and an authored area (a floor and markers placed in the edited world) spawns the player on its marker with a zombie on him in 4 s. The real editor's smoke run (`editor --smoke`) on a project naming the kit passes, and its Play bakes the town's nav mesh (3.1 MB; none without the kit). The autoplay bot: 5 killed before and after.
- Found in step 1: a kit's components are known in the edited world only after a first Play, so a designer adds `rotor.PlayerSpawn` after pressing Play once. It belongs to the Prefabs and Links steps: the editor needs a kit's components while editing. The game's UI is not in the kit: the editor's game view shows no game UI yet (WO-105's game view).
