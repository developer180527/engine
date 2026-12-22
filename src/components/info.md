---
status: as-built
tier: hardened
verified: 2026-12-22
covers:
  - src/components/
tests:
  - tests/component_abi_test.cpp
  - tests/camera_look_test.cpp
  - tests/determinism_gate_test.cpp
  - tests/event_test.cpp
  - tests/sim_purity_check.cpp
  - tests/stress_churn.cpp
  - tests/change_stream_test.cpp   # the change stream (WO-072)
  - tests/change_stream_torture_test.cpp   # random writes and reads against a model; stress lane
---
# Components

## The layout is an ABI, and it is frozen

These structs are not private to the engine. Thirteen of them are hashed into
`engine_abi::componentLayoutHash()`, which `ModuleLibrary::load` uses to decide
whether a kit may touch **live ECS memory** — and whose refusal says *restart the
host*, not *rebuild the module*, because world data survives a reload.

**That hash covers `sizeof` and `alignof` only.** Reordering two same-sized
fields changes neither, so the gate accepts a kit built against the old order and
that kit then reads and writes the wrong field, every frame, in memory the host
owns. Demonstrated rather than argued — swapping `CharacterController::radius`
with `::height`:

```
componentLayoutHash()  before: e369fed4bf52e60f
                        after: e369fed4bf52e60f     ← identical
```

`tests/component_abi_test.cpp` closes that. It is the same treatment
`api_abi_compat_test` gave the API table for the same reason
([`extension-model.md`](../../docs/architecture/extension-model.md) §1.3: *"a
reordered group keeps every size intact and still breaks every Kit"*), and until
2026-08-29 `offsetof` appeared in exactly one file in this tree. Components are
the more exposed of the two surfaces: a kit **writes** them.

Pure-POD components get exact `sizeof` and exact offsets. The four containing
`std::string`/`std::vector` get **field order** instead, because their sizes
differ between standard libraries and freezing a byte count would fail on Linux
for a reason that is not a defect — cross-toolchain mixing is already refused by
`abiFingerprint`.

> **Changing a component layout is always a deliberate act.** Update the frozen
> numbers in the same commit, and expect `componentLayoutHash()` to refuse every
> older module — which is the gate working, not the gate breaking.

**The meaning is part of the ABI too (WO-051).** Each of the fourteen declares
`static constexpr uint32_t kAbiRevision`, folded into the hash when it is not 0.
Raise it when the same bytes come to mean something else, as WO-048 did to
`CollisionEvents` (revision 1: kept with empty lists rather than removed) and
WO-052 to it again (revision 2: plain counts into the contact stream). The
loader then refuses older kits by naming the component, and
[`kit-abi-revisions.md`](../../docs/guides/kit-abi-revisions.md) says what changed.
`kit_abi_headers` (ctest) fails on any edit to these headers until it is recorded
as comment-only or as a revision bump (`scripts/kit_abi_headers.py`).

## Every component carries a classification

`sim_state.h` adds a second frozen property alongside the layout ABI above:
**is this component simulation state?** Its type carries exactly one of
`SimState` or `SimExempt`, registered in `runtime/sim_classification.cpp`.

It exists because a simulation that is not reproducible cannot have behavioural
regression tests. `tests/determinism_gate_test.cpp` hashes classified component
state after every tick and compares runs; the governing rule for what to hash is
**every field that can influence future simulation behaviour** — not every
field, and not the fields that happen to be serialized. `Animator::fade` is in
(it is a crossfade duration and changes the pose sampled on later ticks);
`Camera` is out entirely.

`CameraLook` (2026-09-09) is out for a sharper reason than the rest, and it is
the reason the component exists. A first-person controller must latch the mouse
at RENDER rate or look lags the frame rate — but it then wrote the resulting
orientation into `Transform.rotation`, which IS hashed. That is a render-rate
write to simulation state: BUG-0053's defect class, alive in the tree only
because no gate tier drives input, so nothing measures it. Moving the aim into
its own `SimExempt` component is what makes the latch legal instead of merely
unmeasured. `camera_look_test.cpp` pins both directions — twelve render-rate aim
changes leave the world hash untouched, and writing the same aim the old way
still changes it. **It does not make look deterministic**: yaw and pitch still
accumulate per frame and still feed movement and raycasts, which are simulation.
Closing that needs the input layer named in `runtime/sim_command.h`.

**Adding a component means classifying it.** `simhash::auditCoverage()` fails on
any component type in a world carrying neither tag, and `startSimulation`
refuses such a world by the type's name (WO-143). Every
exemption carries a written reason and the registry refuses one without it — an
exemption with no reason is indistinguishable from an oversight.

`Timers` (`timers.h`) and `SimRandom` (`sim_random.h`) are the simulation's own
singletons: both start from the session's seed, and both are hashed.

A tag carries no state and is not classified: `Made` (`made.h`, WO-142), on
what game code made in a simulating world, which no save or Play snapshot
writes, is no part of the hash, so a take recorded before it replays the same.

`PrefabInstance` and `PrefabPart` (`prefab_link.h`, WO-126) are exempt:
they record where an instance came from, for the editor and the scene save,
and nothing simulated reads them (`prefab_test` audits a world with
instances).

This is deliberately NOT the same question as `SerdeTransient`, and the two
disagree in both directions: `Light.intensity` is serialized and is not
simulation state; `CollisionEvents` is `SerdeTransient` and IS simulation state.
Reflection asks what the inspector and the scene format can see; classification
asks what a divergence would be observable in.

## Rules
- Components must stay POD-ish and serializable: every field either round-
  trips through the scene serializer (`src/scene/entity_serializer.h`) or is
  explicitly runtime-only (like `skinMatrices`).
- New components need: serializer support, MetaRegistry schema (inspector +
  Lua FFI), and inspector UI if user-editable.
- **Serialization checklist — a component is enumerated in THREE places**
  (known duplication; unification is future work):
    1. `scene/entity_serializer.h` (JSON save/load table)
    2. `assets/cookers/scene_cooker.cpp` (JSON → binary)
    3. `runtime/services/scene_service.cpp` (binary → entities)
  Touching only the first makes the component silently vanish from cooked
  scenes. Also: changing any component's LAYOUT invalidates hot-reload
  modules (engine_abi::componentLayoutHash) — restart engine_host.
- **A write in place must be declared** (WO-072). Writing through a mutable
  query column, `get_mut` or `try_get_mut` is invisible to the change stream;
  mark it with `changes::Marks<T>` or `changes::markChanged<T>(e)`, or use
  `set<T>()`. Over-reporting is allowed, missing a write is the bug, and
  `ENGINE_RENDER_TABLE_DIFF=1` names the entity and column of a write that
  was not marked. Mark on the world's own thread: a parallel writer collects
  what it wrote and marks after the join (the animator does).
- **A Transform stream can follow parents** (WO-099): `subscribe(id, true)`
  also reports an entity with `id` as CHANGED when its parent is set, cleared
  or moved, as its Transform is relative to the parent; not when the parent
  goes with the entity or `id` (BUG-0296). The C API asks it for
  `core.Transform`; forward-bgfx's copy relies on it.
- Asset references serialize as registry ids/UUIDs, never raw `Handle`
  values (handles are session-local).
