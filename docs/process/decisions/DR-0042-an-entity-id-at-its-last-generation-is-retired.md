---
status: decided
id: DR-0042
title: An entity id at its last generation is retired, by a patch to flecs; EngEntity stays the flecs id
date: 2026-12-04
source:
  - archive:docs/work/WO-114-a-stale-entity-handle-is-refused-for-ever.md
---

## Decided
WO-114, 2026-12-04. `EngEntity` stays the flecs entity id: 32 bits of index,
16 of generation. flecs frees an id by raising its generation, and at the last
one (0xFFFF) the next free would bring back generation 0, the handle of the
first entity that slot ever named. A local patch to flecs
(`third_party/patches/flecs__retire-id-at-last-generation.patch`, in
`flecs_entity_index_remove`) retires such an id instead. It leaves the dense
array and is never handed out again. Every entity delete goes through that
function: `engDestroyEntity`, a parent's cascade, a deferred delete inside a
query, and the engine's own C++. So a stale handle is refused for ever, with
no check in the C API.

Entity ids still carry no world mark: the C API cannot detect one from
another world. The C++ wrapper checks it where it can (WO-112).

The cost: one compare per delete, and one id per 65,536 reuses of a slot (its
record is in a page flecs already has). Ids run out at 2^32, after about 2^48 frees
in all: nine years at a million a second. And a 10-line patch to carry on
each flecs update; `scripts/apply_third_party_patches.sh` fails loudly if
upstream moves.

## Rejected
- **The engine's own handle** (a table from a wider generation plus a world
  mark to the flecs id, translated at the C API's edge). flecs ids do not cross
  the edge only at calls. Query batches hand out flecs's own entity column
  without a copy (`EngQueryBatch::entities`). `ENG_FIELD_ENTITY` fields are
  written by kits straight into component bytes that the engine's C++ reads.
  Contacts, raycast hits, change streams and renderer picks carry them too.
  Translating all of those means copying every batch or replacing the
  engine's entity model. That is not the edge translation the order
  described, so it was not measured further.
- **A "retired" tag on a still-alive entity**, kept by the C API. Every path
  that deletes would have to know it, the engine's C++ included, and every
  query would have to skip it. The index patch needs neither.
- **Leaving it documented** ("drop a handle long after its entity is gone").
  The header promised a stale handle is refused, and a game that spawns and
  destroys one thing at a time reaches the wrap in 65,536 spawns.

## Why
The promise is in the header that every kit is written against
(`eng_base.h`). Keeping it in the one function that frees ids covers every
caller at the cost of one compare.

## What would reverse it
Upstream flecs gaining a wider generation, or retirement of its own, removes
the patch. A second world sharing entities with the first, which needs the
world mark, would bring the engine's own handle back, at the cost above.
