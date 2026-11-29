---
status: plan
id: WO-096
title: The FPS and AI kits on eng.hpp — the C API grows what they use, then they deal damage through the C combat kit
program: providers
priority: P2
size: L
state: todo
depends: [WO-074, WO-095]
contracts: [kit-abi]
touches:
  - include/eng/eng_world.h
  - include/eng/eng.hpp
  - src/capi/eng_world.cpp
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

## Done when
- [ ] the engine components the two kits use are found through `engFindComponent` as bytes (`core.Camera`, `core.CharacterController`, `core.Light`, `core.MeshRenderer`, `core.Name`), each with a layout test like `core.Transform`'s
- [ ] a physics raycast through the C API (after WO-074, on the provider's world API)
- [ ] input actions read through the C API
- [ ] the FPS and AI kits, in their own repositories, build against `include/eng/` alone and deal damage through `combat.DamageInbox`; then the C combat kit replaces the C++ CombatKit in a project, and the FPS game plays the same
- [ ] the bridge rejected below stays rejected, or this order records why it was needed

## Contract
Nothing: until this lands, `engFindComponent` returns 0 for these engine components, with the message naming what is exposed. The FPS and AI kits keep dealing damage through the C++ CombatKit's flecs contract, so a project that uses them keeps the C++ CombatKit.

Each exposed engine component's bytes become part of the C API, versioned with it.

## Not in scope
A bridge that registers C components at the flecs path of a C++ type of the same name, so unported C++ kits share them. It was considered on 2026-11-29 and rejected:
- it makes flecs paths part of the C API's names, which DR-0029 keeps out;
- a layout mismatch on the C++ side is a flecs assert, which aborts the editor;
- it would be thrown away the day the kits are ported.
