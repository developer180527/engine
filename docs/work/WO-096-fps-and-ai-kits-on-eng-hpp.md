---
status: plan
id: WO-096
title: The FPS and AI kits on eng.hpp — the C API grows what they use, then they deal damage through the C combat kit
program: providers
priority: P2
size: L
state: done
done: 2026-12-02
evidence: tests/fps_shoot_probe.cpp (local label; the owner's fps_shooter with its four kit modules played headless: shooting, damage, death, pickup, look, strafe, aim after a turn, the viewmodel's mesh; red with the combat kit applying no damage and with the kit's pre-fix strafe and yaw); played by the owner in the editor 2026-12-02 (gun drawn, A/D and mouse right, muzzle flash, tracer, pickup, sound)
depends: [WO-074, WO-095]
contracts: [kit-abi]
touches:
  - include/eng/eng_components.h
  - include/eng/eng_world.h
  - include/eng/eng.hpp
  - include/eng/eng_client.h
  - src/capi/eng_world.cpp
  - src/capi/eng_procs.inc
  - tests/eng_components_test.c
  - include/eng/eng_input.h
  - include/eng/eng_physics.h
  - include/eng/eng_debug.h
  - include/eng/eng_engine.h
  - src/capi/eng_play.cpp
  - tests/eng_play_test.cpp
  - include/eng/eng_audio.h
  - include/eng/eng_nav.h
  - src/scene/dynamic_schema.h
  - src/capi/eng_kits.cpp
  - src/capi/eng_internal.h
  - src/runtime/runtime.h
  - src/editor/panels/inspector_panel/kit_component_section.h
  - src/editor/panels/inspector_panel/add_component.h
  - src/editor/panels/inspector_panel/panel.h
  - samples/combat_c/combat.c
  - tests/c_kit_host_test.cpp
  - tests/eng_components_test.c
  - include/eng/eng_anim.h
  - tests/eng_world_scene_test.cpp
  - samples/combat_c/combat.h
  - samples/combat_c/CMakeLists.txt
  - src/tools/engine_player.cpp
  - scripts/shipped_player_check.py
source: WO-094's last item, closed as "cannot yet" (2026-11-29)
---
## Why
The C combat kit (`samples/combat_c`) loads from a project's manifest (WO-094), and C++ kits can be written against the C world through `eng.hpp` (WO-095). But the FPS and AI kits still deal damage through the C++ CombatKit's flecs contract. **The two never meet**, as measured on 2026-11-29 with a probe against `engine_capi`:
- the C API's `combat.DamageInbox` is the flecs entity `::combat.DamageInbox`, a literal name;
- a C++ kit's `combat::DamageInbox` is a different entity, `::combat::DamageInbox`;
- a C++ write of 34 damage is not found by `engGetComponent` (ENG_ERROR_NOT_FOUND).

So replacing the C++ CombatKit with the C one in a project would silently stop every shot and melee hit.

Porting the two kits onto `eng.hpp` is the plan's way (DR-0028, DR-0029: kits off flecs). It is blocked on what the C API does not expose yet. Read from their headers on 2026-11-29, they use:
- **Engine components:** `Camera`, `CharacterController`, `Light`, `MeshRenderer`, `Name` and the serde-transient tag. Only `core.Transform` is exposed.
- **Physics queries:** the gun's and the melee's raycasts.
- **Input:** the controller reads actions through the runtime context.
- **Render helpers:** `primitives` (the primitive library, for muzzle flashes and impacts).
- **Odds and ends:** the logger, and `bx::Vec3` math. The kits can keep their own math.

**What they use, counted on 2026-11-30** (read from the kits, nothing copied):
- **The world:** `Transform`, `Camera`, `CharacterController`, `Light`, `MeshRenderer`, `Name` (the FPS kit picks up entities named `Pickup*`), `SerdeTransient` on the AI kit's runtime state, `EditorAddable` on what a designer adds.
- **Through the old table (`engine_api.h`), which `include/eng/` does not have:**
  - input: action pressed, down and axis, look delta, cursor capture;
  - physics: a raycast, and character move, jump and grounded;
  - debug draw (line, sphere, box), UI text, a sound, navigation paths;
  - the logger.
- **Through `RuntimeContext`:** the primitive library's sphere mesh, for impacts.

## Done when
In three parts:
1. **The world side.** Engine components as bytes, entity names, runtime-only components.
2. **What kits call beyond the world**, through calls that take the `EngWorld*` (a project's kit has no `EngEngine`, engine-api.md §10e).
3. **The port.** The kits in their own repositories, and the C combat kit in place of the C++ one.

- [x] the engine components the two kits use are found through `engFindComponent` as bytes (`core.Camera`, `core.CharacterController`, `core.Light`, `core.MeshRenderer`), each pinned field by field like `core.Transform` now is; `core.Name` is not bytes (a `std::string`) and is `engGetEntityName` / `engSetEntityName` instead
- [x] a kit's component can be runtime-only (`ENG_COMPONENT_TRANSIENT`), as `SerdeTransient` is for C++ ones
- [x] input actions read through the C API, from a kit's system (`eng_input.h`: action state, look delta, cursor capture)
- [x] a physics raycast and the character's move, jump and grounded through the C API (`eng_physics.h`; grounded is `core.CharacterController`'s)
- [x] debug draw, logging, UI text, a sound and a navigation path through the C API, or each recorded as not needed by the port (`eng_debug.h`, `engLog`, `eng_audio.h`, `eng_nav.h`; UI text recorded as not needed: the kits call it only from their editor panel, which a C module has no hook for)
- [x] a mesh handle a kit can get (the primitive sphere) without `RuntimeContext` (`engGetPrimitiveMesh`)
- [x] a C component a designer can add in the editor (what `EditorAddable` does for C++ ones), or recorded as not needed (`ENG_COMPONENT_EDITOR_ADDABLE`; the inspector draws C components from their fields)
- [x] the FPS and AI kits, in their own repositories, build against `include/eng/` alone and deal damage through `combat.DamageInbox`; then the C combat kit replaces the C++ CombatKit in a project, and the FPS game plays the same. Scenes saved with the C++ kits' components still load. (Ported, with the game module, and run headless: see part 3's log. Played headless through its real kits by `fps_shoot_probe`, 2026-12-02: shooting, damage, death, pickup, look and walking. Left: what only a screen shows, by eye in the editor: the impact marker, the muzzle flash and tracer drawn, the viewmodel's bob, and hot reload.)
- [x] the bridge rejected below stays rejected, or this order records why it was needed (2026-12-02: not built; the port needed none, the kits meet on `combat.DamageInbox` through the C API)

## Contract
Nothing: until this lands, `engFindComponent` returns 0 for these engine components, with the message naming what is exposed. The FPS and AI kits keep dealing damage through the C++ CombatKit's flecs contract, so a project that uses them keeps the C++ CombatKit.

Each exposed engine component's bytes become part of the C API, versioned with it.

## Not in scope
A bridge that registers C components at the flecs path of a C++ type of the same name, so unported C++ kits share them. It was considered on 2026-11-29 and rejected:
- it makes flecs paths part of the C API's names, which DR-0029 keeps out;
- a layout mismatch on the C++ side is a flecs assert, which aborts the editor;
- it would be thrown away the day the kits are ported.

## Log
- 2026-11-30 — **Part 1 of 3: the world side.**
  - **Engine components as bytes.** `include/eng/eng_components.h` gives
    `EngCamera` (40 bytes), `EngCharacterController` (32), `EngLight` (40)
    and `EngMeshRenderer` (8). `engFindComponent` finds them as `core.Camera`,
    `core.CharacterController`, `core.Light` and `core.MeshRenderer`, beside
    `core.Transform`.
    - Each C field is pinned to its engine field with `offsetof` and `sizeof`
      in `src/capi/eng_world.cpp`, and each enum's values to the engine's.
      `EngTransform` is pinned the same way now (it was only checked by
      size). Swapping two of `EngLight`'s fields failed the build, naming
      both.
    - A `bool` is a flag byte in C. `engAddComponent` and `engSetComponent`
      store any nonzero byte as 1, since anything else in a C++ `bool` is
      undefined. An enum outside its values is refused, and nothing changes.
    - Defaults are the engine's own, not zeros, for all five.
  - **Names.** `engGetEntityName` copies the name into the caller's buffer
    and returns its whole length; `engSetEntityName` sets or removes it.
    `core.Name` is not found as a component, and the message says where
    names are. The procs list and `eng_client.h` are regenerated (63
    functions).
  - **Runtime-only components.** `EngComponentDesc.reserved0` is now `flags`,
    zero still meaning none. `ENG_COMPONENT_TRANSIENT` keeps a component out
    of scenes, while it stays simulation state. Unknown bits are refused, and
    so is the same name registered with other flags.
  - **`eng.hpp`.** `component<EngCamera>()` and the others find the engine's
    component instead of registering one. `Entity::name()` and `setName()`,
    `ENG_TRANSIENT_COMPONENT`, and `findComponent`'s error is the engine's
    message now.
  - **Tests.** `eng_components_test` (new, plain C): defaults, round trips, a
    query's columns, flag bytes, refused enums, names cut short and asked
    for by length, flags. `eng_world_scene_test`: a transient component is
    not saved and still reaches the sim hash; a camera set through the C API
    is saved by the engine. `eng_cpp_test`: the wrapper's side.
    `eng_header_check` lists the new structs: no implicit padding. Breaks
    each caught: no flag normalising, a transient component saved, zero
    defaults (five checks), two fields swapped (the build).
  - **Found while counting what the kits use.** Beyond the order's list they
    call character moves, cursor capture, debug draw, UI text, a sound,
    navigation and the logger, all through the old `engine_api.h` table. A
    kit in a project gets no `EngEngine`, so part 2's calls take the world.
    The editor's Add Component lists only reflected C++ components, so a C
    kit's component cannot be added by a designer yet. And the port is the
    kits' repositories', which this repository does not edit.
- 2026-11-30 — **Part 2, first half: input, rays, characters, debug draw,
  the log.** Plain calls that take the world, as recommended at part 1 and
  taken up by the owner's "start part 2": a project's kit has no `EngEngine`,
  and module services are refused in this version.
  - **`eng_input.h`.** `engGetActionState` (the draft's `EngActionState`
    layout, by action name, written up to the caller's `struct_size`),
    `engReadLookDelta`, `engSetCursorCaptured`, `engIsCursorCaptured`. This
    is the live device, as the old table's: replayable intents stay later.
  - **`eng_physics.h`.** `engRaycast`, batched (`EngRay`, `EngRayHit`; a ray
    of no direction or length misses). `engMoveCharacter` and
    `engJumpCharacter` refuse an entity with no `core.CharacterController`.
    `grounded` needs no call: part 1 exposed it.
  - **`eng_debug.h`.** `engDrawLine`, `engDrawSphere`, `engDrawBox`, into the
    frame's collector.
  - **`engLog`** (`eng_engine.h`), under the kit's category, copied so the
    kit's string need not outlive the call. No handle.
  - **The same path as the old table.** `src/capi/eng_play.cpp` goes through
    the runtime's `ScriptHost` and `InputManager`, bound to this world, so a
    ported kit behaves the same: a move is a contribution to the step's
    command window, and two in one step add up. With no simulation running
    in the world, rays miss and a move is refused (`ENG_ERROR_UNSUPPORTED`).
  - **Tests.** `eng_play_test` on a program engine, the calls made from a C
    system each fixed step: rays hit, miss and refuse; a character settles,
    walks, two walks add up, it jumps; refusals; debug draw reaches the
    collector; a log line under a copied category; cursor; input from a
    replayed device. Breaks each caught: no stable id on the character (two
    walks then give half the distance), a write past `struct_size`, a
    category kept by pointer, no host found (seven checks).
    `eng_header_check` lists the three new structs. 74 functions now.
  - **Left for part 2:** UI text, a sound, a navigation path, a primitive
    mesh handle, and the editor's Add Component for C components.
- 2026-11-30 — **Part 2, second half: sound, navigation, a mesh, C
  components in the editor.** Part 2 is done.
  - **Found first: BUG-0089.** A scene holding a C kit's component aborted
    the editor at the second Play, and the first Play never got the data.
    The process's scene schema kept the flecs id of the first world that
    registered the component, and every snapshot Play is a fresh world. The
    schema now finds the component by name in each world
    (`DynamicComponentIds`). A world that has not registered it keeps the
    data and saves it back unchanged, and gets it when the kit registers
    there.
  - **C components in the editor.** A C kit runs only in the Play's world,
    so when it starts, its components are registered in the edited world too
    (`engInternalMirrorComponents`), as a C++ kit's `onAttach` registers its
    own. The inspector draws them from their registered fields
    (`kit_component_section.h`), and Add Component lists the ones a kit
    marks `ENG_COMPONENT_EDITOR_ADDABLE`, added with the kit's defaults.
    `ENG_EDITOR_COMPONENT` is the `eng.hpp` spelling. The flag is not part of
    a component's identity: one registrant saying so is enough, and it is
    refused with `ENG_COMPONENT_TRANSIENT`. The combat sample marks
    `combat.Health` addable, not its inbox or death mark.
  - **`eng_audio.h`.** `engPlaySound`, `engPlaySoundAt`, `engStopSound`,
    through the host's audio service. With none, nothing plays and the call
    succeeds (sound 0).
  - **`eng_nav.h`.** `engNavReady`, `engNavFindPath` (into the caller's
    points, cut at its capacity), `engNavProject`. Nothing bakes the
    runtime's navigation mesh yet, so today there is no path, as with the old
    table, and the AI kit steers straight.
  - **`engGetPrimitiveMesh`** (`eng_components.h`): the cube, plane and sphere
    handles for `EngMeshRenderer.mesh`. A headless host has none, and says so.
    Asked through `EngineRuntime::primitiveMesh`, so the C API takes no new
    dependency on `src/render` (the audit's LAYER-03 caught the first try).
  - **UI text: not needed.** The kits call it only from `onEditorUI`, a C++
    kit's panel in the Plug-in Manager. A C module has no editor hook.
  - **Tests.** `c_kit_host_test`: a crate's Health through two snapshot
    Plays (this aborted before the fix), and the editor's path: a scene's
    Health kept before any Play, reaching Play 1, a component in the edited
    world afterwards, Add Component on a barrel with the defaults, both at
    Play 2, both saved. `eng_play_test`: sound with no service and with one,
    a path around a wall on a baked mesh, a capacity of 2 with a canary
    after it, the three meshes. `eng_components_test`: the flag rules.
    Breaks each caught: no handing back of kept data (5 checks), no mirror
    (6), sphere and cube swapped, a path one past capacity, a placed sound
    played unplaced. 81 functions.
  - **Not seen running:** the editor's new inspector section and Add Component
    entries are built but were not opened in the editor here; the logic under
    them is what the tests cover.
  - **Left: part 3**, the port, in the kits' own repositories.
- 2026-11-30 — **Part 3: the port.** The owner allowed editing `Kits/` and
  `fps_shooter/` in place for it (nothing of them enters this repository).
  - **Found first: the game is a third kit.** `fps_shooter`'s game module
    read and wrote `combat::Health`, `combat::Died`, `ai::AiAgent` as C++
    flecs types, so the swap needs all three ported together. And it used
    what the C API did not have, so this repository gained:
    - `core.RigidBody` as bytes (`EngRigidBody`, 44 bytes, pinned field by
      field; enums refused, the gravity flag 0 or 1);
    - `engCloneEntity`: every component and value, but a stable id of its
      own, no children, and no interpolation history (the runtime starts
      one from the placed pose, so no teleport streak). A blob field gets a
      blob of its own. Refused inside a query's iteration;
    - `eng_anim.h`: `engPlayAnimation` (with a fade), `engSetAnimationLooping`,
      `engGetAnimationDuration`, through the host's animator;
    - `engLoadMaterial`: a material by its authored name;
    - `eng.hpp` knows `EngRigidBody`; 86 functions.
  - **The baseline did not play.** Run headless with fixed steps on a copy of
    the project with its committed scene, the unported game spawned zombies
    that never moved. A probe printed their stable ids: all the template's,
    because flecs' `clone()` copies `EntityId`, and a character move goes to
    the entity the id resolves to. WO-097 makes the engine notice.
  - **The ports.** `AIKit`, `FPSPlayerControllerKit` and the game module
    build with only `include/eng/` and the kits' contracts on their include
    paths (`combat.h` from `samples/combat_c`, `ai_contract.h`), and link
    nothing of the engine's. The C++ CombatKit is no longer used:
    `project.json` names `samples/combat_c`'s module, which now has a build
    file of its own. The AI components are `ai.Faction` and `ai.AiAgent`
    (editor-addable) and `ai.AiState`, `ai.AiPerception` (transient). The C
    combat kit's inbox is transient now, as the C++ one's was.
  - **The eye without post-physics.** The FPS kit lifted the camera from
    feet to eye height in `onPostPhysics`, a write the engine already
    reported and discarded (`[Authority] onPostPhysics wrote position ...
    which physics owns`). The C API has no post-physics phase, and needs
    none: the kit raises the camera's `foot_offset` by the eye height for
    the session (and gives it back at stop), so physics writes the eye
    itself. Same rest pose (1.60, grounded), and the warning is gone.
  - **`engine_player --fixed-step`.** Headless, each frame one 1/60 s step.
    Stepped by the clock a headless run is a few seconds of game, different
    each run. The shipped-player check runs it too.
  - **Run headless, 3 600 fixed steps** on the copy with the committed
    scene: zombies spawn on schedule, each with its own stable id and name,
    walk to their 2 m attack range and hit for 8 (the game's tuning); the C
    combat kit applies it, and the game logs every hit, the death at 0 and
    the respawn, 9 times in the minute. The real project, with its current
    scene (no zombie template), loads every module and runs.
  - **Not run:** shooting, the impact marker, the muzzle flash, pickup and
    the viewmodel's bob (a headless run has no input), and hot reload. They
    are the box's last part, to play in the editor.
  - **Scenes:** fps_shooter's scenes hold no kit component (the game adds
    them at run time), so none needs moving from the C++ names.
- 2026-12-02 — **Part 3, played: the FPS game's mechanics, headless.**
  - **Why not in the editor.** The owner's eye is still the check for what is
    drawn, but nothing a screen shows is needed to know the game *plays*: the
    editor's buttons and keys reach the kits through the window input source,
    and a replayed device takes the same path. So `tests/fps_shoot_probe.cpp`
    loads `fps_shooter` with its four kit modules through `engCreateEngine`,
    as `engine_player` does, gets the simulating world through
    `engCreateWorld`, and plays through a `ReplaySource` with the project's
    own `input.json`.
  - **What it plays.** A click fires once; the FPS kit's ray hits a crate
    placed 5 m ahead, and the C combat kit takes 34 off its `combat.Health`
    (66). A muzzle-flash light exists while the shot is fresh and is gone
    after its life. Holding the button a second fires once (semi-auto). Four
    hits leave 0 and `combat.Died`. F carries a `Pickup*` entity 1.3 m ahead
    and F again drops it 1.6 m ahead. 200 counts of mouse motion right turn
    the view 0.5 rad to the right. Half a second of W walks the eye 3.0 m
    forward, grounded. With the crate moved aside, a click misses it.
  - **Break caught.** The C combat kit made to apply no damage: four checks
    red (66, 32, 0 and Died), green again when restored.
  - **Where it runs.** `fps_shooter/` and `Kits/` are the owner's, gitignored,
    so the test is registered only where `fps_shooter/project.json` exists,
    labelled `local`, which no CI lane selects. The kit modules must be built.
  - **Left, by eye in the editor:** the impact marker (a headless host has no
    meshes, so the kit skips it), the muzzle flash and tracer as drawn, the
    viewmodel's bob, and hot reload.
- 2026-12-02 — **The owner played it: A and D swapped, no gun.** Muzzle flash,
  tracer, pickup and sound were right.
  - **Proven first.** `fps_shoot_probe` gained strafing, mouse-up, W after a
    turn, a shot after turning and looking up, and the viewmodel's mesh, with
    "where the view faces" read as the renderer reads it (the camera's world
    matrix). Red before the fixes: D moved 3 m left and A 3 m right; mouse
    right turned the view *left* (0.5 rad); the viewmodel had no mesh.
  - **The cause of both control bugs: WO-033's compensations never reached
    the kit.** WO-033 (2026-10-06) fixed the mirrored image and, with it, the
    editor fly camera's yaw (`-=` to `+=`) and strafe. The FPS kit is outside
    this repository and kept its own pre-fix compensations: `yaw += dx` with
    forward `(-sin yaw, ..., -cos yaw)`, and the strafe subtracted. Each was
    right on the mirrored image and has been mirrored since. The port to
    `eng.hpp` carried both over unchanged (its `quatFromBasis` is the engine's
    `quatFromMatrix`, same convention; the probe's first reading of the view
    through `bx::mul` was the one in error, and was replaced).
  - **The kit's fix** (in its own repository): `m_yaw -= dx * kSens`, and the
    strafe adds the view's right. Mouse look horizontally was inverted too,
    though not reported; the owner checks it by eye.
  - **The gun: the scene had lost it.** `fps_shooter/assets/scenes/main.scene`
    was last saved 2026-09-30 05:24, the day WO-029 fixed "saving a scene drops
    a mesh reference it failed to load". Four entities have no mesh: the
    viewmodel ("Pistol Viewmodel", the camera's child), the pistol in the
    world, the covered car and the house. The first three are restored from
    the project's asset registry (pistol: `pistol_without_mag.gltf`, car:
    `covered_car_2k.fbx`); the house's model is the owner's to name. The
    engine needs no change: WO-029's fix and its tests stand.
  - **After:** the probe passes every check, the strafe and look ones
    included, and a shot after turning hits what the view points at.
- 2026-12-02 — **Closed.** The owner played it in the editor after the fixes:
  the gun is drawn, A and D strafe the right way, and the mouse turns the
  right way; muzzle flash, tracer, pickup and sound were already right. The
  gun is untextured (white); that is the pistol's material, not this order,
  and the house's mesh is still to be named by the owner.
