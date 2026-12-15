---
status: plan
id: WO-159
title: A coverage lane — what the unit lane runs, measured, per folder, on one Linux leg
program: process
priority: P2
size: M
state: todo
transition: false
depends: []
touches:
  - .github/workflows/ci.yml
  - CMakeLists.txt
source: the engine audit of 2026-12-15 (no lane measures coverage; WO-122's promotion bar names it)
---
## Why
Nothing measures which code the tests run. WO-122's promotion bar asks for "torture and fuzz coverage" with no number to read it from. A rough proxy (source files no test names) points at `src/render` (17), `src/runtime` (20) and `src/assets` (11), but a name match is not execution: a file can be named and never run, or run by a test that never names it. Gaps found this session (vsync behind the contract, BUG-0013) were in code that tests reached around rather than through.

## Done when
- [ ] a CMake option (`ENGINE_COVERAGE`) builds with Clang's source-based coverage (`-fprofile-instr-generate -fcoverage-mapping`), each test writing its own profile (`LLVM_PROFILE_FILE` with `%p`), merged by `llvm-profdata`
- [ ] one CI job, Linux x64 Clang, scheduled and on demand (not every push: it is a second build), runs the unit lane under it and publishes a per-folder table (lines and functions) as the job summary and the HTML report as an artifact
- [ ] the report covers `src/` and `include/eng`, not `third_party/` or the tests themselves
- [ ] the first report read and recorded in the log: the five least-covered folders, each with what reaches it today; no gate yet — a threshold is the owner's decision once numbers exist
- [ ] the local way written in `docs/process/` (one command, the report path), so a change's coverage can be read before a push

## Contract
Nothing.

## Log
