---
status: plan
id: WO-097
title: Two entities sharing a stable id — found, refused or renumbered, never resolved to one of them in silence
program: providers
priority: P2
size: S
state: done
done: 2026-11-30
evidence: stable_id_test (both breaks caught); fps_shooter headless with --fixed-step, 3 600 steps, zombies hunt with ids from the session sequence and no duplicate warning; unit 150, fuzz-regress 11
depends: []
touches:
  - src/runtime/runtime_sim.cpp
  - src/components/entity_id_util.h
  - src/components/meta_registry.h
  - src/runtime/sim_classification.cpp
  - tests/stable_id_test.cpp
  - tests/CMakeLists.txt
  - tests/kit_lifecycle_test.cpp
  - src/runtime/scripting/script_host.h
source: WO-096 part 3 (2026-11-30). A headless run of fps_shooter before its port showed every zombie with the template's stable id.
---
## Why
A stable id (`EntityId`) is what save files and the step's command window name an entity by. `EngineRuntime::resolveStableId` returns the first entity it finds with the id, and nothing checks that the id is unique.

Measured on 2026-11-30, in fps_shooter's game module before its port to the C API:
- it cloned its zombie template with flecs' own `clone()`, which copies `EntityId`;
- every zombie then had the template's id (#320 in a probe of a 60-second headless run);
- a character move is composed through the command window, which resolves the stable id, so every zombie's move went to the template. No zombie ever moved, and nothing said why.

`engCloneEntity` (WO-096) gives each copy its own id, so the ported game is right. But any C++ code that still copies an entity with flecs, and any scene file whose ids were hand-merged, can do it again.

## Done when
- [x] the case is reproduced in a test: two live entities with one stable id (flecs' `clone()`, and an id set by hand), each resolving to its own entity afterwards (`stable_id_test`); a move for each, in the ported fps_shooter run
- [x] the engine notices: when two live entities share a stable id it says so once, naming both, and either refuses the command or gives the newer entity a fresh id (decided in this order and recorded in its log: the newer one is renumbered)
- [x] a scene loaded with two entities of one id still renumbers the second one, as `beginEntity` does today, and the test shows it
- [x] found while doing it: an id given inside the simulation is the same on a replay (BUG-0090)

## Contract
Nothing changes for a world whose stable ids are unique, which is every world the engine itself makes.

## Not in scope
Making flecs' `clone()` aware of `EntityId`. Kits are moving off flecs (DR-0029), and `engCloneEntity` is their clone.

## Log
- 2026-11-30 — **Done.**
  - **Renumber, not refuse.** At the set, not at the command: an
    `EntityId` OnSet observer (`watchStableIds`, installed by
    `MetaRegistry::registerAll`, so on every engine world) keeps a
    `StableIdIndex`. An entity given an id another live entity holds gets a
    fresh one, written in place, with a warning naming both. The first holder
    keeps the id, since its references were made to it. Refusing the command
    would have left a copy that can never be moved at all; renumbering at the
    set fixes every later reader too (saves, references, commands).
  - **Found doing it: BUG-0090.** A fresh id inside the simulation came from
    `std::random_device`, which the engine's own rule forbids (`EntityId` is
    hashed), and part 3's `engCloneEntity` did exactly that. While a world
    simulates it now carries a `StableIdSequence` (hashed) that `mintEntityId`
    draws from; outside one, ids stay random. Two runs that clone during the
    simulation now end with the same ids and the same world hash.
  - **`kit_lifecycle_test`** had borrowed fps_shooter's project to load the
    C++ CombatKit, and failed once that game moved to C kits (part 3). It
    writes a project of its own now, naming only that module.
  - **Breaks caught:** minting by `random_device` again (the ids and the hash
    differ between runs); the guard off (the clone keeps the template's id).
  - **Left as it was:** `ScriptHost::charMove` on an entity with no id still
    takes the direct path. It could mint one now.
