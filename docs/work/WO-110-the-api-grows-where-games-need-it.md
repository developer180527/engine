---
status: plan
id: WO-110
title: The API grows where games need it
program: process
priority: P1
size: L
state: todo
depends: []
touches:
  - src/capi/eng_lua.cpp
  - include/eng/eng_assets.h
  - src/scene/dynamic_schema.h
  - src/capi/eng_world.cpp
  - include/eng
  - tests/lua_components_test.cpp
source: the owner, 2026-12-03; docs/plans/api-comparison.md
---
## Why
Ten small tasks written in six engines: ours could not do some everyday ones, and Lua and C could do different things.

## Done when
- [x] **Lua reads and writes kit components.** `get`, `set`, `add`, `has`, `remove`
- [x] A script's `onStart` can use a kit's component
- [ ] **Templates** (prefabs) in C and Lua
- [ ] **Timers** in C and Lua
- [x] **C loads scenes and pushes bodies** (impulse, velocity, teleport)
- [ ] **One list** of what each language can do, checked by a test
- [ ] Text is UTF-8 everywhere in the headers, and bad UTF-8 is refused

## Not in scope
A stability promise: that is 1.0.

## Log
- 2026-12-03 — **Lua components.** Through the component's own field list; blobs are not readable. `add` and `remove` apply when the scripts' turn ends.
- 2026-12-05 — **One surface.** The hand-written Lua tables (`World`, `Input`, `Assets`, `self.entity:`…) are gone; scripts use `eng` only, generated from the C headers. C gained what only Lua had: `eng_assets.h` (meshes, textures, scenes), `engGetTime`, `engSetVelocity`/`engApplyImpulse`/`engTeleport`. Raw keys were dropped (actions only). Entities are integers; each Play has a fresh Lua state. Found on the way: BUG-0235..0237.
