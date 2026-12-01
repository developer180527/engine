---
status: plan
id: WO-052
title: CollisionEvents v2 — a plain-data view into an engine-owned contact stream
program: providers
priority: P1
size: M
state: done
done: 2026-12-01
evidence: collision_events_test (Jolt and Lua; a scripted provider at two substeps), eng_play_test contacts (20 000 scribbled views), physics_conformance_test payload and stride 24; every check red with its fix removed
depends: [WO-051]
contracts: [kit-abi, physics-provider, script-services]
touches:
  - src/components/collision_events.h
  - src/components/contact_stream.h
  - src/physics/physics_plugin.h
  - src/physics/jolt_provider.cpp
  - include/engine/engine_physics_provider.h
  - src/plugins/lua_script_plugin.h
  - include/eng/eng_physics.h
  - include/eng/eng_components.h
  - src/capi/eng_play.cpp
  - src/capi/eng_world.cpp
  - src/runtime/sim_classification.cpp
  - tests/collision_events_test.cpp
  - tests/physics_conformance_test.cpp
  - tests/eng_play_test.cpp
  - docs/guides/kit-abi-revisions.md
source: review 2026-10-03 of WO-048 (b39bbed); restated 2026-12-01 for DR-0028
---
## Why
`CollisionEvents` carries two `std::vector`s across the kit boundary, and "no contact this tick" is only an empty list, which kits must know to check.

A kit compiled against a different standard library, or a different debug setting, reads those vectors wrong. On Windows a kit that grows one allocates from its own runtime's heap and the engine frees it from another: heap corruption. That hazard predates WO-048; the ambiguity is WO-048's.

**Restated 2026-12-01.** This order was written for the C++ kit ABI (`game_module.h`). Since then DR-0028 made the C API (`include/eng/`) the engine's only public boundary, and `game_module.h` is being replaced by `eng_module.h` (`engine-api.md` §8). Measured in the tree:
- a kit on the C API cannot see a contact at all: `eng_physics.h` has rays and characters, and nothing else;
- the flush walks every body that has ever touched something, every tick, to clear its lists, and builds that query each tick. Lua's dispatch builds a second one each tick. With no contact at all, the cost still grows with the bodies that have touched;
- the "several physics steps in one frame" case below does not occur today. The runtime steps the simulation at 1/60 s and physics at the same 1/60 s, so every simulation step is exactly one physics step (probed: 1 substep, every step). The engine's sort would still put a pair's end before its begin if that ever changed, so the stream is ordered by step anyway.

So the stream, the plain-bytes view and the Lua items stand. The C++ helper becomes C calls in `eng_physics.h`, and the view becomes `core.CollisionEvents` in `eng_components.h`.

## Done when
- [x] the engine keeps one contact stream per world: plain records (self, other, began or ended, point, normal, approach speed), each pair recorded in both directions, sorted so an entity's records are contiguous and the order is deterministic (by step, then other, ends before begins within a step)
- [x] `CollisionEvents` becomes plain data, a view into that stream: `{ uint64_t tick; uint32_t first, entered, exited, reserved; }`, exposed as `core.CollisionEvents`. No `std::vector` crosses any boundary. The counts are this step's: a quiet step is zero, and resetting them costs what the last step's contacts cost, not what every body costs
- [x] the component is still added once and never removed, so a tick makes no structural change (WO-048's gain kept)
- [x] kits read it through `engGetContacts(world, &records, &count)` and `engGetEntityContacts(world, entity, &records, &count)`. The records are valid until the next physics step, and the header says so
- [x] the physics provider's contact row gains point, normal and approach speed, by adding at the end (the contract is frozen: it changes only by adding). Jolt fills them; a row read at the old stride still works
- [x] Lua's `onCollisionEnter` / `onCollisionExit` are unchanged and read the stream in its order; no query is built per tick, by Lua or by the flush
- [x] the determinism hash covers the stream
- [x] `kAbiRevision` bumped (WO-051) and the migration guide updated
- [x] tests: a quiet tick reports nothing; structural changes per tick stay 0; the stream's order; a C kit's view agrees with the stream; a kit built against the old layout is refused; the stream view is fuzzed. Each red with its fix removed

## Contract
Changes `kit-abi`: `CollisionEvents` becomes plain data with a stated lifetime for what it points at.

Adds to `physics-provider` (frozen, so by adding only): point, normal and speed at the end of `EnginePhysicsContact`.

Adds to the C API (0.x): `EngContact`, `engGetContacts`, `engGetEntityContacts`, `core.CollisionEvents`.

Nothing: before the first contact an entity has no `CollisionEvents`, and `engGetEntityContacts` returns zero records. A world with no physics provider, or with "physics": "none", has an empty stream.

## Not in scope
Contact "stay" (persisting) events; add them when a game asks.

The impulse a contact applied. Jolt solves after it reports a contact, so the impulse is not known when the record is made. The approach speed is, and it is what impact sounds and damage are scaled by. Add the impulse when a game asks for it.

## Log
- 2026-12-01 — **Restated** for DR-0028 (see Why). Probe: a ball bouncing off
  the floor with gravity off. Each simulation step ran exactly one physics
  substep, and the begin and the end arrived in different steps.
- 2026-12-01 — **Built.**
  - **The stream.** `ContactStream` (`src/components/contact_stream.h`) is a
    singleton on the simulation world, so the C API, Lua and the hash all find
    it from the world. `PhysicsPlugin` reads contacts after each substep,
    tagging each with its substep. At the flush it zeroes the counts the last
    flush wrote and makes two records per contact, sorted by (self, substep,
    other, end before begin, then the payload). Each body's `CollisionEvents`
    then names its run of them. No query runs per step. The one query left
    runs once at Play start: it zeroes counts a stopped Play left behind (see
    the next bullet).
  - **Found while testing: counts survived Stop.** A Play stopped on a step
    with contacts left counts on the entities (in place). The next Play's
    first flush zeroes only what it wrote, so the stale counts stayed.
    `engGetEntityContacts` would have refused them by tick only until the new
    Play's step count reached the old one. Fixed by zeroing every view at Play
    start; `collision_events_test` §2 shows it red without the fix.
  - **The provider's row** grew by adding: point, normal (A towards B) and the
    approach speed at the begin, from Jolt's manifold and the bodies' point
    velocities before the solver runs. Jolt's per-step sort now compares the
    payload as well, since one pair can begin once per sub-shape pair from
    different workers. A reader at the old 24-byte stride gets the old fields
    and no byte past them; the provider used to refuse any stride below its
    own row. `physics-provider.md` notes the row and the per-substep read.
  - **The C API.** `EngContact` (48 bytes), `engGetContacts` and
    `engGetEntityContacts` in `eng_physics.h`, and `core.CollisionEvents`
    (24 bytes), appended so the other components keep their ids. A kit reads
    contacts in FIXED_UPDATE, one step late and each step's once. The header
    says why not UPDATE: a catch-up frame would lose steps there.
    `engGetEntityContacts` trusts the view only as far as the stream agrees:
    tick, bounds, and self at both ends.
  - **Lua** dispatches from the stream in its order, looking up the instance
    per record (a handler that spawns a scripted entity can grow the
    instance list).
  - **Moved for the audit.** The stream first lived in `src/physics/`, which
    gave `runtime → physics` and `capi → physics` edges, and the first made a
    cycle (LAYER-03, LAYER-06). Moved into `src/components/`, which every user
    already depends on. `collision_events.h` no longer reaches flecs.
  - **Tests, each red with its fix removed:**
    - `collision_events_test` §1 (Jolt and Lua; unchanged bounce, peak 3.61,
      4 enters and 4 exits): the stream's shape every tick, begin payloads,
      quiet steps, no archetype change. Red: no mirror record (10 fails),
      counts not zeroed, Jolt's normal reversed.
    - §2, a scripted provider at two substeps per step: begin then end across
      substeps, and Stop then Play. Red: the old sort (3 fails), no Play-start
      zeroing.
    - `eng_play_test`, contacts: a ball made through the C API lands at
      5.48 m/s (a 1.5 m fall predicts 5.42). The slice agrees with the stream,
      FIXED_UPDATE timing holds, refusals work, and 20 000 scribbled views
      return nothing outside the stream. Red: no bounds check (SIGBUS); no
      self check (599 records belonged to another entity).
    - `physics_conformance_test`: payload, and stride 24. Red: Jolt refusing
      the old stride.
    - A kit built against the old layout is refused by layout and by revision
      (2); the existing gates cover it (`component_abi_test`,
      `tests/module_abi` gate).
