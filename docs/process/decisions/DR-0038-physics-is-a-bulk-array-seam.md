---
status: decided
id: DR-0038
title: Physics is a bulk-array seam; the engine keeps the sync with the world
date: 2026-11-29
source:
  - docs/architecture/provider-abi.md
  - archive:docs/work/WO-074-physics-on-the-world-api.md
---

## Decided
A physics provider implements a C table, `EnginePhysicsProviderV1`
(`include/engine/engine_physics_provider.h`), and never sees the world:
- it creates and destroys bodies from plain descriptions;
- each step it takes one array of writes (kinematic targets, velocities,
  impulses, teleports) and returns only the bodies that moved, and the
  contacts that began or ended;
- raycasts are batched;
- the character controller is a separate, optional group of the same table,
  and a provider without one says so.

The engine keeps the sync with the world, once, for every provider, in its
physics plugin:
- which entities have bodies, and spawning and despawning them;
- refusing a parented body;
- the marked write of awake bodies' transforms;
- `CollisionEvents` without archetype churn;
- the deterministic order of contacts.

## Rejected
- **The provider reads and writes bodies through the world API**
  (`eng_world.h`: queries over `core.RigidBody`, the change stream for spawns,
  WRITE_MARKED for awake bodies). That is what WO-074 first said, and what
  engine-architecture.md §3.2 suggests. Rejected because:
  - `RigidBody` and `CharacterController` hold `bool`, `enum class` and
    `bx::Vec3`, which provider-abi.md rule 6 keeps off a C boundary, so they
    would need C mirrors anyway;
  - `CollisionEvents` holds `std::vector`s and cannot be C bytes, so contacts
    need an array channel either way;
  - every physics provider would reimplement the same ECS sync, refusals and
    ordering, and differ in them.

## Why
The owner (2026-11-29), choosing between the two after the conflict between
WO-074 and provider-abi.md §4.2 was laid out. It is provider-abi.md's design,
whose rules came from audio's seam (`EngineAudioProviderV1`): the provider owns
its resource and schedule, bulk calls take `(ptr, count, stride)`, only what
changed crosses. The world API is proven for providers by the renderer contract
instead (WO-075), the provider that genuinely needs a read-only view and the
change stream.

## What would reverse it
A physics provider that cannot work from bodies and arrays, for example one
that must read arbitrary components of its own each step. That one would get
the world API beside this table, not instead of it.
