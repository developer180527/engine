---
status: as-built
contract: prefab-format
kind: data
state: provisional
owner: src/assets
header: src/assets/prefab.h
implementations:
  - real: src/assets/prefab.h
  - null: none
tests:
  - tests/prefab_test.cpp
  - tests/editor_prefab_test.cpp
  - tests/asset_identity_test.cpp
covers:
  - src/assets/prefab.h
  - src/components/prefab_link.h
verified: 2026-12-19
---

# prefab-format: a tree of entities placed many times (WO-126)

A **prefab file** (`.prefab`, project-relative, e.g. `assets/prefabs/Door.prefab`):

```json
{"prefab": 1, "entities": [ root, then descendants, parents before children ]}
```

Each entity is written as a scene writes it (`EntitySerde::saveEntity`, disk
mode). Ids are the prefab's own. The first entity is the root and has no
parent, and every other entity's parent is listed before it (so no entity is
under itself, there are no cycles, and the root reaches every entity).
`prefab::entitiesOf` refuses anything else (BUG-0271).

A **saved instance** is one entry in a scene's `entities`:

```json
{"id": 123, "parentId": 7, "prefab": {"uuid": "4c0ffee0-...", "path": "assets/prefabs/Door.prefab"},
 "prefabOverrides": {"entities": {"<prefab id>": {"set": {...}, "remove": [...]}},
                     "removed": [<prefab id>, ...]}}
```

`uuid` is the file's sidecar's (`Door.prefab.asset`, WO-144): a load or cook whose `path` no longer holds it
finds the prefab with it among the project's sidecars (`prefab::resolveFiles`); a save writes it
(`prefab::stampFiles`). An instance with `path` alone, or a uuid no prefab has, is read by its path.

**What a copy keeps of its own**, per entity of the prefab:
- `set`: the components it changes, keyed as in a scene, a kit's as
  `reflected/<type>`. A component the prefab's entity has is stored as its
  changed fields only; a field set to `null` is one the copy lacks. A
  component the prefab's entity lacks is stored whole.
- `remove`: the components it removed.
- `removed`: the prefab's entities it deleted. What is under them goes too.

The root's `transform` and `name` are always the copy's own. Everything else
comes from the file, so an edit to the file reaches every copy.

**Expanded**, an instance is its entities, each marked
`"prefabPart": {"root": <instance id>, "source": <prefab id>}`; the root also
carries `"prefab"`. Ids are deterministic:
- the root takes the instance's id;
- each other entity takes `prefab::partId(instance, source)`.

So a reference to a part of an instance holds across loads. A reference
between the prefab's own entities is an integer above 2³² equal to one of
their ids. It is moved between the file's ids and the instance's.

Who expands and collapses:
- The editor's scene load expands instances; its save collapses them.
- The cook expands them, so the game loads plain entities and never reads a
  prefab file.
- In memory (undo, Play's snapshot), instances stay expanded, with their marks
  as the components `PrefabInstance` and `PrefabPart` (`components/prefab_link.h`).

## Nothing
A missing or malformed prefab file is a warning, and the instance is loaded as
it was saved: its root alone, with its overrides kept as an unknown component
and written back unchanged. Nothing authored is lost. There is no null
implementation because the format is data: a host that never calls
`prefab::expand` sees the entry as an entity it cannot read, and keeps it the
same way.

## Ownership
`prefab::Loader` returns a pointer that the loader owns and keeps valid for
its own lifetime (`prefab::FileLoader` caches each file it reads). The other
functions take and return JSON by value or by reference, and hold nothing.

## Threading
Pure functions over JSON, so any thread may call them. A `FileLoader` belongs
to one thread at a time. The cooker runs on CookService's worker with a loader
of its own.

## Timing
Synchronous. Expanding and collapsing are linear in the scene's entities plus
each instance's prefab entities, done once per load, save or cook, never per
frame. A cooked scene is stale when a prefab it places is newer than it
(`sceneDependsOnNewerAssets`).

## Errors
`prefab::entitiesOf` returns null with a reason. `expandOne` returns false and
logs the instance's id and path. `collapseOne` returns nothing when the file
is gone, and the entities are then saved as they are. Nothing throws: every
read of untrusted JSON goes through `core/json_read.h` or checks the type.
Not supported: a prefab inside a prefab (making a prefab writes plain
entities), and a part of an instance moved to another parent (the prefab's
tree wins on the next load).
