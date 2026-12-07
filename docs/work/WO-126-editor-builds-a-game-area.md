---
status: plan
id: WO-126
title: The editor builds a game's area — pieces, prefabs, triggers and links, nav, an exit to the next area, and Play from there
program: process
priority: P1
size: L
state: todo
depends: [WO-124, WO-125, WO-105]
touches: [src/editor, include/eng, src/runtime, samples/last_rotor, src/assets/prefab.h]
contracts: [prefab-format]
source: the owner, 2026-12-06 ("the editor is not well established for me to create game levels")
---
## Why
The Last Rotor is many small areas (a tunnel, a school, a street). In each, the player fights zombies and finds the way out: a key for a door, a ladder, a crate to climb, a gap to jump. Each area paces it differently, with tougher zombies, until a base and a helicopter end the game. The areas are the game, laid out by hand and tuned by playing them, but today the level is code (`level.cpp`). The editor (ImGui; WO-105 not started) places, moves, duplicates, undoes and plays a snapshot. It has no prefabs, snapping, trigger volumes, links between entities, nav bake, or exit to the next scene, and a game's behaviour runs in its Play only as a kit (`KitHost`), while The Last Rotor is an executable.

## Done when
In this order; each needs the ones before it.
- [x] **The game in the editor:** The Last Rotor's systems and components run in the editor's Play as a module kit (`last_rotor_kit`), from the same sources its executable builds (`last_rotor_kit_test`). The editor's tools are libgui only (DR-0045), so the steps below follow WO-105. Key, door, ladder and exit join as each is built
- [x] **Laying out:** grid, angle and surface snapping; duplicate in place and in a row; drop a mesh or prefab where the cursor points (a prefab once there are prefabs)
- [ ] **Prefabs:** an entity tree placed many times; an edit to the prefab reaches every copy, and a copy can override fields. A door, a ladder, a key and a zombie spawn first
- [x] **Triggers and links:** a sensor volume that reports enter and leave through the C API; a component field naming another entity (this key opens that door), picked in the inspector and kept through save, load, duplicate and prefabs
- [x] **Navigation:** WO-125's editor box (bake, draw, stale mark)
- [x] **The next area:** an exit names the next scene; reaching it loads that scene, and health, ammunition and kills carry across
- [x] **Play from here:** start at the editor camera or a chosen spawn; Stop returns to the edit as it was
- [ ] **Proven:** one area (a locked door, its key, a ladder, three spawns, an exit) built in the editor with no new game code; the autoplay test kills, takes the key, opens the door and loads the next area

## Contract
The trigger and link calls in `include/eng/`; in the scene format, what a prefab copy keeps of its own ([prefab-format](../contracts/prefab-format.md)).
- **Nothing:** a missing or malformed prefab file is a warning, and its instance loads as saved (its root, its overrides kept unread) and is saved back unchanged.

## Not in scope
Terrain, foliage, visual scripting, cutscenes, streaming worlds. Puzzle logic stays in the game's code; the editor places and links it.

## Log
- 2026-12-06 step 1: the game is an `eng::module` (`samples/last_rotor/src/module.cpp`), one `Game` per world. At a world's start it reads `rotor.PlayerSpawn` and `rotor.ZombieSpawn` markers (saved with a scene). A world with none gets the code-built town square, which places the same markers. Then it bakes the nav mesh, spawns the player and zombies, and adds the systems. `sample_last_rotor` links it in (`EngineOptions::modules`, new); `last_rotor_kit` is the same sources as a shared library for a project's `"kits"`. `last_rotor_kit_test` plays it as the editor does: a snapshot Play builds the town, Play again leaves one of everything, and an authored area (a floor and markers placed in the edited world) spawns the player on its marker with a zombie on him in 4 s. The real editor's smoke run (`editor --smoke`) on a project naming the kit passes, and its Play bakes the town's nav mesh (3.1 MB; none without the kit). The autoplay bot: 5 killed before and after.
- Found in step 1: a kit's components are known in the edited world only after a first Play, so a designer adds `rotor.PlayerSpawn` after pressing Play once. It belongs to the Prefabs and Links steps: the editor needs a kit's components while editing. The game's UI is not in the kit: the editor's game view shows no game UI yet (WO-105's game view).
- 2026-12-07 laying out, in the libgui editor (WO-126 stays `todo`: its dependencies are not done, and the board refuses an active order with an unfinished dependency; the work is WO-105's editor). `editor/core/layout.h`, GUI-free:
  - picking: a mesh by its bounds (turned, scaled, parented), an entity with no mesh by a 0.3 m sphere, never the demo grid; a click off the gizmo selects, empty space clears.
  - surface snapping: pressing on the selection and dragging slides it over what is under the pointer, its bounds resting on it along the surface's normal, on the grid while snapping. One undo step.
  - Duplicate (Cmd+D): the tree, new ids, references inside it pointing at the copy, one undo step. Duplicate the copy after moving it and the next lands the same step on.
  - a model dropped from Assets onto the Scene View rests where it was dropped once its mesh loads.
  - `editor_layout_test`; the libgui smoke clicks, duplicates, slides and undoes in the real editor. Grid and angle snapping were the gizmo's already.
- Found while laying out: undoing the delete of a parent brought back the parent alone (BUG-0262); add and delete now snapshot the whole tree. Not done: a model dropped or spawned from Assets is not an undo step (it loads asynchronously; the snapshot would hold the placeholder), and the ImGui editor's Edit > Duplicate menu item is still empty (Cmd+D works there).
- 2026-12-07 prefabs, the mechanism. Format and contract: `src/assets/prefab.h`, `docs/contracts/prefab-format.md`.
  - A scene saves an instance as one entry: the file's path, plus what the copy changed, field by field. That covers components set or removed, the prefab's entities deleted, and the root's place and name.
  - The editor's load expands instances into entities whose ids are the same on every load; its save collapses them. The cook expands them, so the game never reads a prefab file. A newer prefab makes the cooked scene stale.
  - Editor (`editor/core/prefab_tools.h`, Edit menu): Create Prefab, Apply to Prefab, Revert to Prefab. Placing is a drop from Assets or opening the file; one undo step. Apply reaches every copy under its own fields. A duplicated instance is an instance of its own.
  - Tests: `prefab_test` (format, save and load, cook, determinism gate), `editor_prefab_test` (create, place, apply, revert, duplicate, save and reopen), and the libgui smoke.
  - The packed golden changed because two schemas were registered. The old one is kept as `every_component.before_prefab.packed.cooked` and still loads.
- Not done in the Prefabs box: the door, ladder, key and zombie-spawn prefabs. They need the game's door, key and ladder components (the Triggers and links step), and a kit's components to be known in the editor before a first Play (found in step 1). Not supported: a prefab inside a prefab, a part moved to another parent within its instance, and undo of a prefab file written.
- 2026-12-07 triggers and links.
  - Sensors: `RigidBody::sensor` (kit ABI revision 2; `EngRigidBody.sensor`; scene key `sensor`) and `ENGINE_PHYSICS_BODY_F_SENSOR` with `ENGINE_PHYSICS_CAP_SENSORS`. Nothing collides with a sensor and rays pass it. What enters and leaves is a begin and an end through `engGetContacts` and `core.CollisionEvents`, asleep or not, characters too. Jolt's own sensor contacts miss sleeping bodies and characters, so the provider asks the world what overlaps each sensor after a step that moved something (`stepSensors`), and nothing when nothing moved. The inspector has a Sensor box. Tests: `physics_conformance_test` (a crate falls through, a character walks through, a ray passes, a teleport out ends it) and `eng_play_test` (through the C API).
  - Links: a kit component's `ENG_FIELD_ENTITY` field is picked in the inspector by dropping a hierarchy row on it, one undo step (`editor/core/entity_link.h`), and kept through save, load, duplicate and prefabs (`editor_link_test`, `editor_libgui_panels_test`). Found: undo and redo of a kit component dropped its entity references (BUG-0263).
  - The packed golden changed with the new field; the old one is kept as `every_component.before_sensor.packed.cooked`.
  - Not done: an engine component that names another entity (none needs one yet); a picker other than the drop (a list of named entities); undo of a kit component's other fields.
- 2026-12-07 navigation: WO-125's editor box, logged there. Bake Navigation keeps the mesh in the scene (`core.NavMesh`), draws it, marks it stale, and Play starts with it (`editor_nav_test`). Found: BUG-0264.
- 2026-12-07 the next area.
  - Engine: `engChangeScene(world, path, &out)` (`eng_assets.h`, Lua `eng.changeScene`). The next scene loads first, then every scene loaded now is unloaded, the one the simulation started with included: the editor's Play adopts its snapshot as a loaded scene, and a shipped game's first scene already is one. The next scene's navigation mesh is loaded, or none. What the game made itself stays. Refused inside a query's iteration. `scene_change_test`: in Play, in place, from a system, a scene that does not load.
  - Found: a scene loaded during the editor's Play went into the edited world and stayed after Stop (BUG-0265). The scene service now follows the simulation's world.
  - The game: `rotor.Exit` (designer-addable; `scene` names it, `street` for `assets/scenes/street.scene`) on a sensor. The player walking into it changes the area: he is put on its PlayerSpawn, its zombies rise, and its mesh is used, or one is baked. Health, ammunition and kills carry because the player is the game's, not the scene's. They are on his body as `rotor.Survivor` between steps, so a test or a save reads and writes them. `last_rotor_kit_test` gives him 42 health, 5 / 7 rounds and 3 kills, and an exit on his spawn: he stands in the street with all of it.
  - Not done: a fade or loading screen (the change is in one step; a large scene stalls it, and `engPreloadScene` first is the way round it); the town square (code-built, not a scene) cannot be left by an exit.
- 2026-12-07 play from here.
  - Engine: `EngineRuntime::setPlayStart` before a session; `engGetPlayStart` (`eng_world.h`, Lua `eng.getPlayStart`) gives the game the camera's eye or the chosen entity's place, a yaw, and the entity's copy in the snapshot. NOT_FOUND without one, as in a shipped game. Stop forgets it.
  - Editor: a Play menu (Play, Play from Here, Play from Selection, Stop) in the libgui editor. Stop already returned the edit as it was, since Play runs in a snapshot; the test checks the saved scene and the camera are unchanged.
  - The game: the player starts at the play start (his eye at the camera's), and Try again brings him back there; a chosen PlayerSpawn's own yaw wins. An exit's next area starts at its own spawn.
  - Tests: `editor_play_from_test` (the session with the game's kit: plain Play, from Here, from a plain entity, from a PlayerSpawn, nothing selected, Stop), and the libgui smoke runs Play from Here.
  - Not done: no default keys for either (bind them in the shortcut map); the ImGui editor has neither.
- 2026-12-07 the editor's right-click menus, and the town square as a scene.
  - libgui editor: right-click below the hierarchy rows gives the "+ Add" items, and below the files New Folder, New Lua / Python / C++ Script, Reveal, Refresh (the rows had theirs). On a Mac, Ctrl+click is the right click, for the menus and the camera's look. `editor_libgui_panels_test` right-clicks each.
  - `samples/last_rotor/project`: an editor project, the town square as `scenes/town_square.scene` with its six looks as `.material` files on the engine's standard shader. Written by `last_rotor_export_town` (`samples/last_rotor/tools`), which runs level.cpp at Play and saves what it built. `last_rotor_town_export` writes it afresh, fails if the committed copy differs (re-run the tool after a change to level.cpp), and opens it as the editor does on a first open. A material may name `standard.shader` with no copy in the project: the material cooker looks among the engine's shaders last.
  - Found: a headless save dropped every built-in mesh (BUG-0266); a material named by a scene before it was cooked was dropped by the next save, the editor's own on quit included, which is every material on a project's first open (BUG-0267).
  - The kit's path in project.json is relative to the `build` tree.
- 2026-12-07 the HUD in the editor's Play, the Game View as the game's screen, fullscreen only.
  - The window as project data: project.json's `"window"` (`mode`, `width`, `height`, `resizable`, `userModeChange`), and `engGetProjectWindowDesc` (`eng_window.h`), the desc a game made from the project opens its window with.
  - The Game View is the game's window: a fullscreen game's screen is the primary monitor, letterboxed into the panel; a fixed window at its size, never scaled up; a resizable one the panel (`editor/core/game_screen.h`). The target has its own size (`setGameViewSize`). The game's screen UI is built at the screen's size and drawn over the Game View (`setGameScreen`, `setScreenUiOnGameView`); the pointer inside the picture and the keys the game has reach it, translated. Stop ends it.
  - Kits get libgui: `eng/eng_libgui_client.h` and the engine's `libgui_*` table are generated from libgui.h (`scripts/gen_libgui_client.py`, `libgui_client_current`); libgui's headers install with the SDK when it has game UI.
  - The Last Rotor: fullscreen only (borderless, `NO_USER_MODE_CHANGE`), in `main.cpp` and in the project's `"window"` (the exporter writes it, the check compares it). The kit builds ui.cpp and shows the HUD and the game over at Play (no title, no pause menu: Play, Stop and Escape are the editor's), and none at all where the engine's libgui does not load. In the editor, Play shows 270 HUD frames in 300 (`--frames 300 --play`).
  - The capture copy now runs after the UI views, so the Game View reads back as shown. The project's project.json was ignored by the repo's `.gitignore` and is now kept.
  - Tests: `game_screen_test` (the block, the C API's desc, the fit, the points), `game_view_ui_test` (the UI over the Game View, in pixels; red with the drawing removed).
  - Not done: the game's cursor shape in the Game View; a pause menu in the editor's Play; the editor's Game View on a monitor other than the primary.
