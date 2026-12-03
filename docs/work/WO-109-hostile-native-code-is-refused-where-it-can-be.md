---
status: plan
id: WO-109
title: Wrong C and C++ calls are refused, not crashes
program: process
priority: P1
size: M
state: done
done: 2026-12-03
evidence: native_torture and eng_api_misuse_test, green on the plain, SDL3, ASan, TSan and Release builds
depends: []
touches:
  - src/capi/eng_capi.cpp
  - src/capi/eng_world.cpp
  - src/capi/eng_live.h
  - scripts/native_torture.py
  - tests/eng_api_misuse_test.cpp
  - tests/torture/native_torture_host.cpp
source: the owner, 2026-12-03; tests/torture/results-native-2026-12-03.txt
---
## Why
72 hostile cases through the C API, one process each: 20 crashed the engine. 17 more (`wild_*`) break the process directly.

## Done when
- [x] **Behaviour report.** Normal, ASan and TSan builds
- [x] **Threads.** A call from the wrong thread is `ENG_ERROR_WRONG_THREAD`, for every call that is not thread-safe
- [x] **Ended things.** An iteration, world or engine that has ended is refused
- [x] **Iterations left open** by a system, and a system that ends its own, do not break the next step
- [x] **Exceptions.** One leaving a system does not wedge the engine
- [x] **The engine's own entities** (component ids, built-ins) cannot be destroyed or changed
- [x] `native_torture` runs as a test on the unit lane, ASan and TSan included

## Not in scope
`wild_*`: native code shares the process, so writing random memory, freeing what the engine owns, `abort()` and endless loops cannot be stopped.

## Log
- 2026-12-03 — **Report.** No fixes yet.
- 2026-12-03 — **Crashes fixed, 20 to 0** (BUG-0131 to BUG-0136), and the data races. Three junk-pointer cases left `wild_`: 75 fair cases, 14 wild. Every call is refused off the engine's thread, reads too. The old C API (`include/engine/engine_api.h`) is not covered, nor is Windows (`native_torture` runs on macOS and Linux).
- 2026-12-03 — **The C++ wrapper too** (BUG-0137): an exception through `eng.hpp` still ended the program.
