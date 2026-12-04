---
status: plan
id: WO-114
title: A stale entity handle is refused for ever, and names one world
program: process
priority: P1
size: M
state: todo
depends: []
touches:
  - include/eng/eng_base.h
  - src/capi/eng_world.cpp
  - tests/eng_api_misuse_test.cpp
source: two external reviews, 2026-12-04 (limitation "16-bit generation"; finding A2), measured
---
## Why
`eng_base.h` promises that a stale handle "is refused rather than crashing". For entities that holds only until the generation wraps. `EngEntity` is the flecs id, and flecs keeps 16 bits of generation (`ECS_GENERATION_MASK`). Measured on 2026-12-04: one entity destroyed, then 65,536 create-and-destroy cycles. flecs reused the same slot every time, and at exactly 65,536 the destroyed handle named a new, live entity, and `engSetEntityName` on it was accepted. A game that spawns and destroys things quickly cycles one slot that fast. A kit that kept a dead enemy's handle then silently acts on whatever came next. Queries and systems already retire a slot at its last generation (BUG-0161); entities do not. And entity ids carry no world mark, so two worlds give out the same ids (WO-112 checks this in the C++ wrapper; the C API cannot).

## Done when
- [ ] **A decision, recorded as a DR,** between, at least: (a) the engine retires an entity id whose generation is about to wrap, so flecs never hands it out again, if flecs allows it (look at `ecs_set_version`, `ecs_make_alive` and the entity index), at the cost of one id per 65,536 reuses; (b) `EngEntity` becomes the engine's own handle, with a wider generation and the world's mark, translated at the C API's edge, at the cost of a lookup on every call, measured before it is chosen. The handle stays 64 bits, so the ABI does not change shape.
- [ ] The test from the measurement, kept: 65,536 reuses, then the stale handle is refused by every entity call (`STALE_HANDLE`). It fails first.
- [ ] If (b): an entity from another world is refused by the C API, the way a query from another world is.
- [ ] `eng_base.h` says what is promised, and the cost is in the DR.

## Log
