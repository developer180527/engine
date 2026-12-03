---
status: plan
id: WO-108
title: A hostile or broken script cannot take the game down
program: process
priority: P1
size: M
state: active
depends: []
touches:
  - src/plugins/lua_script_plugin.h
  - src/runtime/scripting/script_host.h
  - src/runtime/scripting/lua_bindings.h
  - src/components/transform_hierarchy.h
  - scripts/script_torture.py
  - tests/torture/script_torture_host.cpp
source: the owner, 2026-12-03; tests/torture/results-2026-12-03.txt
---
## Why
143 hostile Lua scripts, one process each: 22 crashed the game, 11 froze it, 3 ran it out of memory, and 7 stopped a good script running beside them.

## Done when
- [x] **No crash.** BUG-0123 to BUG-0128; `script_torture` runs the scripts as a test
- [ ] **Endless loops stop.** A call that runs longer than 2 seconds (the owner's number) is stopped and its script with it, wherever it runs: load, start, update, collision, destroy, finalizers, inside pcall. A project setting changes it or turns it off
- [ ] **Limits for each script.** Memory, and entities created
- [ ] **Files.** Loads open files inside the project only, and never a device
- [ ] **Shared tables are read-only.** A script cannot break `Log`, `World` or the entity methods for another
- [ ] Each fixed group leaves `PENDING` in `scripts/script_torture.py`; `PENDING` is empty at the end

## Not in scope
Native kits: they share the process and can do anything.

## Log
- 2026-12-03 — **Crashes fixed, 22 to 0** on the plain, Release and ASan builds. Four deep-recursion scripts overflow the stack in ASan builds only and are left out there.
