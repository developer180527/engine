---
status: plan
id: WO-108
title: A hostile or broken script cannot take the game down
program: process
priority: P1
size: M
state: done
done: 2026-12-04
evidence: script_sandbox_test, script_time_limit_test; script_torture.py 158 cases, none pending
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
- [x] **Files.** Loads open files inside the project only, and never a device (`script_paths.h`: links followed, regular files only, no Windows device names; a script module the same)
- [x] **Shared tables are read-only.** A script cannot break `Log`, `World` or the entity methods for another (guarded tables in our Lua; `script_sandbox_test`)
- [x] Each fixed group leaves `PENDING` in `scripts/script_torture.py`; `PENDING` is empty at the end

## Not in scope
Native kits: WO-109.

Memory and entity limits: the owner decided against them (2026-12-03). How much a game uses is the developer's choice. `runaway_memory_*`, `runaway_coroutines` and `runaway_entities` stay as reports (`NO_LIMIT`).

## Log
- 2026-12-03 — **Crashes fixed, 22 to 0** on the plain, Release and ASan builds. Four deep-recursion scripts overflow the stack in ASan builds only and are left out there.
- 2026-12-03 — **Freezes fixed, 10 of 11.** The limit is a flag our copy of Lua checks: 0–3 % on benchmarks, and 65 ns for each call; Lua's count hook made function calls 2.3× slower. Finalizers (`__gc`) are refused: Lua runs them inside another script's call. 11 new endless scripts and one of path forms. `runaway_entities` still freezes.
- 2026-12-03 — **CI failed on slow machines**: the runner called a run over 20 s frozen. Now frozen is 30 s with nothing logged, or 240 s in all.
- 2026-12-04 — **Review of the work so far** (BUG-0164 to BUG-0168): a binary chunk as a script file crashed the game (text only now); `return pcall(loop)` ran the whole limit every frame; a chain of weak-keyed tables froze the collector where no limit reaches (weak keys alone are strong in our Lua); a cycle check trusted stale queued parents; a raycast took an infinite length.
- 2026-12-04 — **Files.** A script's paths were checked as text only: a link in the project led out of it, to `/dev/zero` or anywhere, and a pipe (`mkfifo`) blocked the game for ever, as a load or as a script module. Every path a script names now goes through `script_paths::refuse` where the service that opens it looks: inside the project with links followed, an ordinary file, no part Windows reads as a device (`NUL`, `COM1`...). With no project a script opens nothing.
- 2026-12-04 — **Shared tables.** One state, so `Log = nil`, `Log.info = f`, `math.floor = nil` or a write to an entity's metatable broke every other script (6 of the 11 `tamper_` scripts stopped the witness). A first version read globals and libraries through `__index` views: 38 % slower on a loop of library calls. Our Lua now guards tables (`lua_guardtable`, `ENGINE_CHANGES.md`): every write, raw included, is checked, and reads cost nothing; writes elsewhere 1 %. The engine's globals cannot be replaced, the libraries and engine tables are read-only, the strings', globals' and entities' metatables are locked; scripts still make and share globals of their own. `PENDING` is empty; 158 scripts pass `--check`.
- 2026-12-04 — **Global writes measured.** The entry above left them out: a loop of global writes took 5.6 times as long with the lock (three lookups a write). Now 2.2 times, about 3 ns a write (BUG-0176).
