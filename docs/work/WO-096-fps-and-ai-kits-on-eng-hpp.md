---
status: plan
id: WO-096
title: The FPS and AI kits on eng.hpp — the C API grows what they use, then they deal damage through the C combat kit
program: providers
priority: P2
size: L
state: active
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
- [ ] debug draw, logging, UI text, a sound and a navigation path through the C API, or each recorded as not needed by the port (debug draw and `engLog` done; UI text, sound and navigation left)
- [ ] a mesh handle a kit can get (the primitive sphere) without `RuntimeContext`
- [ ] a C component a designer can add in the editor (what `EditorAddable` does for C++ ones), or recorded as not needed
- [ ] the FPS and AI kits, in their own repositories, build against `include/eng/` alone and deal damage through `combat.DamageInbox`; then the C combat kit replaces the C++ CombatKit in a project, and the FPS game plays the same. Scenes saved with the C++ kits' components still load.
- [ ] the bridge rejected below stays rejected, or this order records why it was needed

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
