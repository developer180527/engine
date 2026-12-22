---
status: reference
---
# Known and not fixed

What is wrong, or is a cost we chose, and has no test. One bullet each. When one
is fixed, delete it; if it was a defect, add its line to [bugs/FIXED.md](bugs/FIXED.md).
A `- **where** <path>` line under a bullet links it to the work orders that touch
that path: `work_orders.py brief` shows it to whoever starts one. A question
that becomes planned work moves into its order and leaves this page.

## CI

- **A bug on Linux or Windows can sit on main for a day.** Those legs run when a
  push touches `PORTABILITY_PATHS`, and nightly; otherwise only macOS runs.
  - **where** .github/workflows/ci.yml
- **A race only `script_torture` reaches can sit for a day.** Under TSan it runs
  nightly; pushes run it under ASan and on every build leg.
- **Building the tests is mostly linking.** About 325 programs, most of them the
  whole engine, and the compiler cache does not cache links.
  - **where** tests/CMakeLists.txt
- **`jobs_fuzz_test` failed 3 of ~50 runs, only while the machine was starved.**
  All during a coverage report on a disk 3 GB from full; then 0 of 120 (60 idle,
  60 every core busy). The wake-up handshakes read correct. Untried: memory pressure.
  - **where** src/core/jobs/jobs_native.cpp

## Platforms

- **Windows kits built the C++ way do not link.** A DLL must resolve its symbols
  at link time, and `hot_reload_game` resolves them from the host at load. C kits
  (`ENG_CLIENT`) do not have this problem.
  - **where** src/runtime/kit_host.h

## Rendering

- **One far object wastes sorting precision** (`depthOf`, `maxDist`). Harmless
  until transparency is sorted by depth.
  - **where** src/render/world/sort_key.h

Moved into orders: cache manifest names, cook
diagnostics (WO-117), cook determinism across machines (WO-118), id truncation
(WO-115), the uniform limit (WO-090), pixel tests (WO-098), kit load, `devMu`
and world matrices (WO-121), vendored libraries' heaps (WO-119), and physics
scale, attachment and authority (WO-120).
