---
status: plan
id: WO-114
title: A stale entity handle is refused for ever, and names one world
program: process
priority: P1
size: M
state: done
done: 2026-12-04
evidence: tests/eng_api_misuse_test.cpp (65,536 reuses, then the stale handle refused by every entity call: FAILED (14) before the patch); third_party/patches/flecs__retire-id-at-last-generation.patch; DR-0042; BUG-0184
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
- [x] **A decision, recorded as a DR,** between, at least: (a) the engine retires an entity id whose generation is about to wrap, so flecs never hands it out again, if flecs allows it (look at `ecs_set_version`, `ecs_make_alive` and the entity index), at the cost of one id per 65,536 reuses; (b) `EngEntity` becomes the engine's own handle, with a wider generation and the world's mark, translated at the C API's edge, at the cost of a lookup on every call, measured before it is chosen. The handle stays 64 bits, so the ABI does not change shape.
- [x] The test from the measurement, kept: 65,536 reuses, then the stale handle is refused by every entity call (`STALE_HANDLE`). It fails first.
- [x] If (b): an entity from another world is refused by the C API, the way a query from another world is. Not applicable: (a) was chosen, and the C API still cannot tell (DR-0042, `eng_base.h`).
- [x] `eng_base.h` says what is promised, and the cost is in the DR.

## Log
- 2026-12-04: done. Chose (a), in flecs itself: `flecs_entity_index_remove` retires an id freed at generation 0xFFFF (10 lines, as a patch in `third_party/patches/`), so every delete path is covered, the engine's C++ included, at one compare per delete and one id per 65,536 reuses of a slot. (b) was rejected without measuring: flecs ids also cross the API inside query batches (zero-copy), `ENG_FIELD_ENTITY` component bytes, contacts, hits, streams and picks, so it is a new entity model, not an edge translation (DR-0042). So the C API still cannot detect an entity from another world. `eng_base.h` and `eng_world.h` say so. Measured: the 65,536th entity after a destroy had its handle, and 14 calls on the stale handle were accepted; with the patch, none.
