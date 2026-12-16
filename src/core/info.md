---
status: as-built
tier: hardened
verified: 2026-12-16
covers:
  - src/core/
tests:
  - tests/profiler_test.cpp
  - tests/arena_test.cpp
  - tests/stress_deep_tree.cpp
  - tests/stress_swarm.cpp
  - tests/assetlib_log_test.cpp     # assetlib_log.cpp: assetlib's log into elog
---
# Core

## Purpose
Dependency-light fundamentals used by every other subsystem. Nothing here may
include renderer, ECS, or editor headers.

**Checked, not merely stated** (2026-09-16): `scripts/engine_audit.py`'s
`LAYER-01` rule fails the build on a renderer, ECS or editor include in this
directory. It was written against a tree where this paragraph was already false
— `entity_id_util.h` and `transform_utils.h` both included `<flecs.h>` — and
both moved out rather than the rule being softened. `<bx/math.h>` is not counted:
it is the math library, the same exclusion `check_gpu_seam.py` makes.

## Rules
- Keep this layer header-only and free of engine state; it should compile in
  a unit test with no GPU, no ECS, no filesystem.
- **An unknown OS is a compile error, never silently POSIX** (WO-006). OS
  code is `#if defined(_WIN32) … #elif ENGINE_OS_POSIX … #else #error "port: …"`,
  with `ENGINE_OS_POSIX` defined once in `os_family.h`. A `#else` that suits any
  OS says `// any OS: <why>` on the same line. Audit rule OS-01 enforces both,
  and `docs/process/porting.md` is the generated list of every `port:` item.
- **Every thread has an 8 MB stack, on every OS** (`thread_start.h`, `kStackBytes`):
  the engine's threads ask for it, and the main thread, sized when a program is
  linked, gets it on Windows through `engine_core`'s `/STACK` (1 MB otherwise; Lua
  and job-system torture cases overflowed there alone, WO-157).
