---
status: as-built
tier: working
verified: 2026-11-29
covers:
  - src/physics/
  - include/engine/engine_physics_provider.h
tests:
  - tests/physics_conformance_test.cpp
---
# src/physics — physics behind a C table

Physics as a provider behind `EnginePhysicsProviderV1`
(`include/engine/engine_physics_provider.h`). DR-0038; WO-074;
[provider-abi.md](../../docs/architecture/provider-abi.md) §2 and §4.2.

| file | job |
|---|---|
| `physics_host_services.h` | the ENGINE's half: the Physics heap, the job pool and the log, as `EnginePhysicsHostServices` |
| `jolt_provider.cpp` | Jolt behind the table: no flecs, no engine C++ header |
| `jolt_jobs_adapter.h` | Jolt's `JobSystem` over the host's `submit` (moved from `src/plugins/`) |
| `null_physics_provider.cpp` | the null provider: bodies kept and never moved, no contacts, rays miss, no characters |

## Purpose
The provider never sees the world. The engine keeps the sync with the ECS,
once, for every provider:
- which entities have bodies, and refusing parented ones;
- marked writes of awake bodies' poses;
- `CollisionEvents`;
- the order of contacts.

The provider gets bodies as descriptions and answers with arrays.

**Per substep** the engine writes kinematic targets, velocities, impulses and
teleports, then calls `step`. **Once a frame** it reads back:
- only the dynamic bodies that may have moved;
- only the contacts that began or ended.

Raycasts are batched. The character controller is an optional group, NULL
without `ENGINE_PHYSICS_CAP_CHARACTERS`.

## State (2026-11-29, WO-074 part 1)
The table, both providers and the conformance suite are in. The engine does
not use them yet: `JoltPlugin` (`src/plugins/jolt_plugin.h`) still simulates
in-process. It only shares the job adapter and the host services. Part 2
makes `JoltPlugin` and `NullPhysicsPlugin` the engine side over the table.

## What the Jolt provider keeps of JoltPlugin
- **Capacity grows with content (WO-050).** Nothing is allocated before the
  first body. Growth is a rebuild:
  - bodies are re-added in creation order, with their sleep state;
  - characters are re-created;
  - contacts are carried across by handle, so a contact that persists
    through the rebuild is neither begun nor ended again.
- **Contacts.** One mutex for the queue (WO-049, DR-0010). Sorted before
  they are resolved, each pair's ends before its begins (BUG-0054).
- **Kinematic targets** are reached with a real velocity (BUG-0058). A
  target is now kept until changed, so a body that has arrived stays put
  without being written every substep.
- **A character's capsule** turns only about its up axis (BUG-0059).
- **What counts as moved.** The dynamic bodies awake before or after a step,
  so a body that goes to sleep in a step is reported for it.

## Tests
`physics_conformance_test` runs the same checks on every provider built in,
held to what its caps claim. Two deliberate breaks were caught on
2026-11-29:
- dropping the re-report suppression after a rebuild;
- pushing a character's full rotation.
