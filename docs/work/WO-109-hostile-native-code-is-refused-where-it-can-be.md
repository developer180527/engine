---
status: plan
id: WO-109
title: Wrong C and C++ calls are refused, not crashes
program: process
priority: P1
size: M
state: todo
depends: [WO-108]
touches:
  - src/capi/eng_capi.cpp
  - src/capi/eng_world.cpp
  - scripts/native_torture.py
  - tests/torture/native_torture_host.cpp
source: the owner, 2026-12-03; tests/torture/results-native-2026-12-03.txt
---
## Why
72 hostile cases through the C API, one process each: 20 crashed the engine. 17 more (`wild_*`) break the process directly.

## Done when
- [x] **Behaviour report.** Normal, ASan and TSan builds
- [ ] **Threads.** A call from the wrong thread is `ENG_ERROR_WRONG_THREAD`, for every call that is not thread-safe
- [ ] **Ended things.** An iteration, world or engine that has ended is refused
- [ ] **Iterations left open** by a system, and a system that ends its own, do not break the next step
- [ ] **Exceptions.** One leaving a system does not wedge the engine
- [ ] **The engine's own entities** (component ids, built-ins) cannot be destroyed or changed
- [ ] `native_torture` runs as a test on the unit lane, ASan and TSan included

## Not in scope
`wild_*`: native code shares the process, so writing random memory, freeing what the engine owns, `abort()` and endless loops cannot be stopped.

## Log
- 2026-12-03 — **Report.** No fixes yet.
