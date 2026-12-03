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
  - src/runtime/scripting/script_watchdog.h
  - third_party/lua/src
  - src/components/transform_hierarchy.h
  - src/project/project_context.h
  - scripts/script_torture.py
  - tests/torture/script_torture_host.cpp
source: the owner, 2026-12-03; tests/torture/results-2026-12-03.txt
---
## Why
143 hostile Lua scripts, one process each: 22 crashed the game, 11 froze it, 3 ran it out of memory, and 7 stopped a good script running beside them.

## Done when
- [x] **No crash.** BUG-0123 to BUG-0128; `script_torture` runs the scripts as a test
- [x] **Endless loops stop.** A call that runs longer than 2 seconds (the owner's number) is stopped and its script with it, wherever it runs: load, start, update, collision, destroy, finalizers, inside pcall. A project setting changes it or turns it off
- [ ] **Files.** Loads open files inside the project only, and never a device
- [ ] **Shared tables are read-only.** A script cannot break `Log`, `World` or the entity methods for another
- [ ] Each fixed group leaves `PENDING` in `scripts/script_torture.py`; `PENDING` is empty at the end

## Not in scope
Native kits: WO-109.

Memory and entity limits: the owner decided against them (2026-12-03). How much a game uses is the developer's choice. `runaway_memory_*`, `runaway_coroutines` and `runaway_entities` stay as reports (`NO_LIMIT`).

## Log
- 2026-12-03 — **Crashes fixed, 22 to 0** on the plain, Release and ASan builds. Four deep-recursion scripts overflow the stack in ASan builds only and are left out there.
- 2026-12-03 — **Freezes fixed, 10 of 11.** The limit is a flag our copy of Lua checks: 0–3 % on benchmarks, and 65 ns for each call; Lua's count hook made function calls 2.3× slower. Finalizers (`__gc`) are refused: Lua runs them inside another script's call. 11 new endless scripts and one of path forms. `runaway_entities` still freezes.
- 2026-12-03 — **CI failed on slow machines**: the runner called a run over 20 s frozen. Now frozen is 30 s with nothing logged, or 240 s in all.
