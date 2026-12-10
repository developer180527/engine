---
status: as-built
contract: physics-provider
kind: c-abi
state: frozen
owner: include/engine
header: include/engine/engine_physics_provider.h
implementations:
  - real: src/physics/jolt_provider.cpp#enginePhysicsJoltProvider
  - null: src/physics/null_physics_provider.cpp#enginePhysicsNullProvider
tests:
  - tests/physics_conformance_test.cpp
covers:
  - include/engine/engine_physics_provider.h
  - src/physics/
verified: 2026-12-10
---

# physics-provider — physics, replaceable behind a C table

`EnginePhysicsProviderV1`: the table a physics engine implements (DR-0038).
Jolt is the real one and the null provider the floor; PhysX, Havok and Rapier
are the intended others. The provider never sees the world. The engine's physics
plugin keeps the sync with the ECS and hands the provider bodies as
descriptions. `tests/physics_conformance_test.cpp` is an executable
specification, run on every provider built in. Frozen since WO-074 put the
engine on it (2026-11-30): it changes only by adding or by a V2.

## Nothing
The null provider is "physics: none":
- bodies are kept, with what is written to them (teleports, velocities,
  kinematic targets), and never move on their own;
- no contacts, every ray misses, no character group;
- `ENGINE_PHYSICS_CAP_SIMULATES` is clear, which is how a caller tells it
  from a broken provider.

A ray stops at a character's capsule (WO-124): the hit's appended `character`
names it, `body` 0; a provider whose rays pass through leaves it 0.

A provider without a character controller leaves that group's four functions
NULL and its cap clear. A feature a provider does not have answers
`ENGINE_PHYSICS_E_UNSUPPORTED` (`setParam` included).

## Ownership
- The engine owns its structs and arrays. The provider copies what it keeps
  during the call.
- The provider owns its bodies, characters and world. Handles are opaque, 0 is
  none, and a destroyed handle is refused (`E_NOT_FOUND`) rather than reused
  for another object.
- The host services pointer is never null and outlives the instance, and the
  provider allocates through it (the Physics heap).
- Jolt's allocator hooks and factory are process-wide. The first instance
  sets them up and the last takes them down.

## Threading
- Every call comes from one thread at a time, the simulation thread.
- Inside a call the provider may use the engine's workers through `submit`,
  which may run the job inline, and must be done with them when the call
  returns.
- Contact callbacks on the provider's side are its own business; what the
  engine sees is the resolved array.

## Sensors
A body made with `ENGINE_PHYSICS_BODY_F_SENSOR`, by a provider with
`ENGINE_PHYSICS_CAP_SENSORS` (WO-126), stops nothing and is not hit by rays.
Each movable body or character that comes to overlap it is a contact row
that begins (userA the sensor, userB the other, point the other's position,
normal and speed zero), and one that ends when it stops overlapping, whether
either is awake or not. Static bodies and other sensors are not reported;
something destroyed inside ends silently. A provider without the cap makes
the body an ordinary one. Jolt asks the world what overlaps each sensor after
any step that could have moved something, since its own sensor contacts miss
sleeping bodies and characters; with nothing moving it asks nothing.

## Timing
- **Per substep:** `writeBodies` then `step(dt)`, characters stepped inside
  it. A provider may skip a character whose update could not move it (Jolt
  skips one standing still on still ground while no dynamic body is awake);
  what that must not break is pinned by the conformance test's "a character
  at rest".
- **After each substep:** `readContacts` (only begins and ends), so the
  engine knows which substep made each (WO-052). A provider owes nothing
  more than "since the last read"; reading less often is still correct.
- **Once a frame:** `readBodies` (only bodies that may have moved, or
  `READ_ALL`). Both reads are paged, continuing where the last call stopped,
  and a short page ends the pass.
- "May have moved" allows a superset, never a subset. A provider may track
  nothing until the first moved-only read and answer it with every dynamic
  body; Jolt does, so a caller that only reads `READ_ALL` (the engine) pays
  for no tracking.
- Kinematic targets are kept until changed.
- Everything is synchronous: nothing is pending after a call returns.

## Errors
- Results are `ENGINE_PHYSICS_OK` or a negative `ENGINE_PHYSICS_E_*`. A bad
  argument is `E_INVALID` and changes nothing.
- In `writeBodies` and `writeCharacters` a bad row is reported in the result
  while the other rows still apply.
- A step that dropped contacts at a full cache returns OK. `overflowSteps`
  counts it, the provider logs it once per kind through the host, and Jolt
  grows the world for the next step.
- Nothing escapes a call: no exception, panic or longjmp.

## The contact row
`EnginePhysicsContact` grew once, by adding at the end (WO-052): on a begin,
the point where the bodies touch, the unit normal from A towards B, and the
speed they approached at along it; zero on an end. A reader passing
`ENGINE_PHYSICS_CONTACT_SIZE_V1` (24) as the stride gets the first four
fields and nothing past them; a stride below it reads nothing. A provider
from before the change writes only the first four, which a reader that zeroes
its rows sees as zero. The conformance test checks the payload and the old
stride on every provider built in.
