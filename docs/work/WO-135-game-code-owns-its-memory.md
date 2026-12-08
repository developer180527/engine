---
status: plan
id: WO-135
title: Game code's memory in the eng API — its own tags, level arenas, pools and budgets; GPU memory visible
program: providers
priority: P2
size: M
state: todo
depends: []
touches:
  - include/eng/
  - src/capi/
  - src/core/memory/
  - src/plugins/lua_script_plugin.h
source: owner 2026-12-08 ("scripts have no custom memory management")
---
## Why
The `eng` API, which Lua is generated from and kits are moving to (WO-123), has no memory functions. The old kit table had a tagged `alloc`, `frameAlloc` and `taggedBytes`, but a game cannot name its own tag, free a level's allocations at once, pool its zombies, set a budget or see GPU memory. Lua stays garbage-collected, as gameplay scripts are in every engine; this is for C and C++ game code and kits, plus the numbers a Lua script may read.

## Done when
- [ ] **`eng_memory.h`:** alloc and free by tag, aligned; the frame arena; bytes and peak per tag
- [ ] **Game tags:** a game registers named tags after the engine's; they show in the profiler and the budget telemetry like `NavBake`
- [ ] **Arenas:** create with a capacity, allocate, reset, destroy; an arena bound to a scene is reset when that scene unloads
- [ ] **Pools:** fixed-size blocks, O(1) get and put, counted under their tag
- [ ] **Budgets:** set and read per tag; going over warns once and is reported to the game, never silently
- [ ] **GPU memory:** the renderer's numbers by category (textures, buffers, targets, driver), from its `stats`, the same on every renderer that has them
- [ ] **Lua:** reads all of the above; a project caps the Lua state's memory and sets its collector's step
- [ ] **Proof:** the Last Rotor's zombies come from a pool and each level's data from a scene arena; leaving a level returns its arena, shown by `mem_test` and in this log

## Not in scope
Manual memory in Lua. Allocating GPU memory directly (WO-133 declares resources; the renderer owns them).
