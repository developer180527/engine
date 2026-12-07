---
status: as-built
tier: working
verified: 2026-12-07
covers:
  - src/physics/
  - include/engine/engine_physics_provider.h
tests:
  - tests/physics_conformance_test.cpp
  - tests/physics_authority_test.cpp
  - tests/physics_runtime_sync_test.cpp
---
# src/physics — physics behind a C table

Physics as a provider behind `EnginePhysicsProviderV1`
(`include/engine/engine_physics_provider.h`). DR-0038; WO-074;
[provider-abi.md](../../docs/architecture/provider-abi.md) §2 and §4.2.

| file | job |
|---|---|
| `physics_plugin.h` | the ENGINE's half: `PhysicsPlugin`, the sync with the ECS over any provider's table (flecs, by design) |
| `physics_host_services.h` | the ENGINE's half: the Physics heap, the job pool and the log, as `EnginePhysicsHostServices` |
| `jolt_capacity.h` | Jolt's capacity tiers (WO-050), shared by the provider and `JoltPlugin`'s stats |
| `jolt_provider.cpp` | Jolt behind the table: no flecs, no engine C++ header. A world with fewer than 64 active rigid bodies steps on Jolt's single-threaded job system, in the caller: handing a small step to the pool cost more in waking and spinning workers than the work (a Last Rotor bot run: 1.10 s of CPU to 0.06 s, same result, 2026-12-06). A character standing still on still ground, with no move asked, skips its update while no dynamic body is awake; adding, removing or teleporting any body wakes them all (idle zombies were 60 % of The Last Rotor's physics step). With no body awake and nothing edited, Jolt's update is not run at all, except once after the last body fell asleep or after an edit, when Jolt reports the contacts that ended |
| `jolt_jobs_adapter.h` | Jolt's `JobSystem` over the host's `submit` (moved from `src/plugins/`); since Jolt 5.7 it implements `CreateJobs` too, which `PhysicsSystem::Update` uses for its per-step jobs (WO-101 stage 4) |
| `null_physics_provider.cpp` | the null provider: bodies kept and never moved, no contacts, rays miss, no characters |

## Purpose
The provider never sees the world. The engine keeps the sync with the ECS,
once, for every provider:
- which entities have bodies, and refusing parented ones. From what changed,
  not a scan: the `RigidBody`, `CharacterController` and `Transform` change
  streams, subscribed once the world has physics content (an empty game makes
  none). A spawn that cannot happen yet (no Transform, parented, a failed
  create) is retried each step until it can. A descriptor changed on an
  entity that has a body (shape, size, sensor, material, motion type, a
  character's radius) remakes the body, keeping its linear velocity but not
  its spin (BUG-0270);
- marked writes of awake bodies' poses;
- the contact stream (`components/contact_stream.h`): every contact that began or
  ended, from both sides, sorted by entity, and each body's
  `CollisionEvents` counts into it (WO-052);
- the order of contacts.

The provider gets bodies as descriptions and answers with arrays.

**Per substep** the engine writes kinematic targets (only those whose Transform
was written), velocities, impulses and teleports, calls `step`, and reads the contacts that began or ended (with,
on a begin, the point, normal and approach speed). **Once a frame** it reads
back only the dynamic bodies that may have moved.

Raycasts are batched. The character controller is an optional group, NULL
without `ENGINE_PHYSICS_CAP_CHARACTERS`.

## State (2026-11-30, WO-074 done)
The engine runs on it, and the contract is frozen. `JoltPlugin` (`src/plugins/jolt_plugin.h`) is
`PhysicsPlugin` bound to the Jolt provider, and includes no Jolt. Every
existing physics test passes unchanged on it.

`NullPhysicsPlugin` stays as it was, on purpose: over the null provider it
would publish a physics service and own every dynamic body's pose, and
"physics: none" must behave as it always has.

What `PhysicsPlugin` keeps exactly as before the seam:
- **Every dynamic body written back on every call** (`READ_ALL`), marked
  only when it moved. A gameplay write to a dynamic body, asleep or not, is
  discarded (BUG-0057, `transform_authority_test`). Moved-only reads are in
  the table for a later decision.
- **Writes once a frame.** Kinematic targets and character headings are
  written once, before the substeps, since the provider keeps a target.
- **The cost.** The 2 000-box pile steps at the speed of the direct Jolt
  calls it replaced (1.52 ms before, 1.46 ms after, Release; provider-abi.md
  §4.2). The write-back's entity-to-row index is kept across steps and
  checked on use, rebuilt when a body is spawned or destroyed.
- **Hints at Play.** The provider is told the scene's body and movable
  counts, so Jolt sizes its world once, as JoltPlugin did. The broad phase is
  optimised once, at the first step.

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
- **A body can fit its mesh** (`fitToMesh`): sized from the mesh's bounds when
  made, written back, offset by `center` (`RotatedTranslatedShape`).
- **A character has an inner body** (`mInnerBodyShape`): rays and other characters
  stop at it (BUG-0249); it reports no contacts and counts in capacity.
- **Sensors** (`RigidBody::sensor`, WO-126): a Jolt sensor body, which nothing
  collides with and rays pass. Its overlaps come from `stepSensors`, a
  `CollideShape` per sensor after a step that moved something, diffed into
  begins and ends: Jolt's own sensor contacts miss sleeping bodies and
  characters (a kinematic inner body moved without waking).
- **What counts as moved.** The dynamic bodies awake before or after a step,
  so a body that goes to sleep in a step is reported for it. Tracked only
  from the first moved-only read, which returns every dynamic body: the
  engine reads `READ_ALL` and pays for none of it.
- **Kinematic targets** are driven from a set of the bodies that have one,
  not a walk over every body.

## Tests
`physics_conformance_test` runs the same checks on every provider built in,
held to what its caps claim. Deliberate breaks it caught:
- dropping the re-report suppression after a rebuild;
- pushing a character's full rotation;
- a first moved-only read that misses what moved in untracked steps;
- a kinematic target left out of the driven set (2026-11-30).

A body goes when its entity dies or its RigidBody is removed, and a character
when its CharacterController is, with its `CharacterState` (BUG-0097: an entity that lived on without
the component kept its collider); `physics_authority_test` §7 holds it.
`physics_authority_test` §6 holds the write-back's index: a body spawned
mid-play, and one spawned in the frame another was destroyed, both fall in the
ECS. Never rebuilding the index failed both; trusting a miss whenever the row
count was unchanged (no spawn counter) failed the second.
