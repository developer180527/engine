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
  - src/runtime/scripting/lua_bindings.h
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
- [ ] **C loads scenes and pushes bodies** (impulse, velocity, teleport)
- [ ] **One list** of what each language can do, checked by a test
- [ ] Text is UTF-8 everywhere in the headers, and bad UTF-8 is refused
- [ ] Calls that can be refused return an EngResult

## Not in scope
A stability promise: that is 1.0.

## Log
- 2026-12-03 — **Lua components.** Through the component's own field list; blobs are not readable. `add` and `remove` apply when the scripts' turn ends.
