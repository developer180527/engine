---
status: plan
id: WO-110
title: The API grows where games need it
program: process
priority: P1
size: L
state: done
depends: []
touches:
  - src/capi/eng_lua.cpp
  - include/eng/eng_assets.h
  - src/scene/dynamic_schema.h
  - src/capi/eng_world.cpp
  - include/eng
  - tests/lua_components_test.cpp
source: the owner, 2026-12-03; docs/plans/api-comparison.md
done: 2026-12-12
evidence: d56c8080 and 4b92d80b; eng_lua_test, eng_timer_test, lua_eng_current, capi_headless_torture_test
---
## Why
Ten small tasks written in six engines: ours could not do some everyday ones, and Lua and C could do different things.

## Done when
- [x] **Lua reads and writes kit components.** `get`, `set`, `add`, `has`, `remove`
- [x] A script's `onStart` can use a kit's component
- [x] **Templates** (prefabs) in C and Lua
- [x] **Timers** in C and Lua
- [x] **C loads scenes and pushes bodies** (impulse, velocity, teleport)
- [x] **One list** of what each language can do, checked by a test
- [x] Text is UTF-8 everywhere in the headers, and bad UTF-8 is refused

## Not in scope
A stability promise: that is 1.0.

## Log
- 2026-12-03 — **Lua components.** Through the component's own field list; blobs are not readable. `add` and `remove` apply when the scripts' turn ends.
- 2026-12-05 — **One surface.** The hand-written Lua tables (`World`, `Input`, `Assets`, `self.entity:`…) are gone; scripts use `eng` only, generated from the C headers. C gained what only Lua had: `eng_assets.h` (meshes, textures, scenes), `engGetTime`, `engSetVelocity`/`engApplyImpulse`/`engTeleport`. Raw keys were dropped (actions only). Entities are integers; each Play has a fresh Lua state. Found on the way: BUG-0235..0237.
- 2026-12-10 — **Templates, timers, UTF-8** (d56c8080, 4b92d80b): `engSpawnPrefab` (refused inside a query's iteration; `eng_lua_test`), timers (`engCreateTimer`, fires taken, never more than a period left; `eng_timer_test`), and saves that never throw on bad UTF-8 (U+FFFD, warned).
- 2026-12-12 — checked off against the code: every string an `ENG_API` function takes is checked as UTF-8, names by `engInternalCheckText` and the 14 path functions by `checkPathArg` (the headless torture test feeds random bytes); the one list is `gen_lua_eng.py`, where every C function is generated, hand-written or excluded with its reason, and `lua_eng_current` fails on one unplaced.
