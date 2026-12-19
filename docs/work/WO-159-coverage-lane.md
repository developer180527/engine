---
status: plan
id: WO-159
title: A coverage lane — what the unit lane runs, measured, per folder, on one Linux leg
program: process
priority: P2
size: M
state: done
done: 2026-12-19
evidence: "CI nightlies 50252616808 and 50461128688: the Coverage (Linux x64, Clang) job green; scripts/coverage.py; docs/process/coverage.md"
transition: false
depends: []
touches: [.github/workflows/ci.yml, CMakeLists.txt, scripts/coverage.py, docs/process/coverage.md]
source: the engine audit of 2026-12-15 (no lane measures coverage; WO-122's promotion bar names it)
---
## Why
Nothing measures which code the tests run. WO-122's promotion bar asks for "torture and fuzz coverage" with no number to read it from. A rough proxy (source files no test names) points at `src/render` (17), `src/runtime` (20) and `src/assets` (11), but a name match is not execution: a file can be named and never run, or run by a test that never names it. Gaps found this session (vsync behind the contract, BUG-0013) were in code that tests reached around rather than through.

## Done when
- [x] a CMake option (`ENGINE_COVERAGE`) builds with Clang's source-based coverage (`-fprofile-instr-generate -fcoverage-mapping`), each test writing its own profile (`LLVM_PROFILE_FILE` with `%p`), merged by `llvm-profdata`
- [x] one CI job, Linux x64 Clang, scheduled and on demand (not every push: it is a second build), runs the unit lane under it and publishes a per-folder table (lines and functions) as the job summary and the HTML report as an artifact (green on the nightlies of 2026-12-18 and 12-19)
- [x] the report covers `src/` and `include/eng`, not `third_party/` or the tests themselves
- [x] the first report read and recorded in the log: the five least-covered folders, each with what reaches it today; no gate yet — a threshold is the owner's decision once numbers exist
- [x] the local way written in `docs/process/` (one command, the report path), so a change's coverage can be read before a push

## Contract
Nothing.

## Log
- 2026-12-16 `ENGINE_COVERAGE` (Clang only, refused otherwise) instruments what is added after the vendored libraries: `src/` and the tests. `scripts/coverage.py <dir>` runs a label with each binary writing a pool of four profiles (`%4m`, merged as processes end: one file per process, `%p`, filled a 13 GB disk), merges them, and writes `summary.md` (per folder, least covered first; on CI the job summary) and `html/`. It reads every test binary and every executable the tests start (`engine_cook`, the player...), whose profiles were otherwise dropped, and lists the source files no binary contains: those are absent from llvm-cov's numbers, not 0 %. Built `-g0`: debug info is most of a build's size (9.5 GB here even so). The CI job `coverage` (Linux x64 Clang, nightly and on demand, artifact `coverage-html`) is written and not run yet: the second item stays open until it has.
- 2026-12-16 The first report, on macOS (AppleClang), the unit lane: lines 76.9 % (43 192 / 56 180), functions 79.5 %, 381 files from 270 binaries, 313 MB of profiles. 21 of 150 source files (6 598 lines) are in no binary: the wgpu and librhi renderers (not built in this configuration), the other OSes' files, `player_conformance` and `slang_bgfx`. The five least covered, and what reaches them today:
  - `src/editor/libgui` 25.3 % — one test, `editor_libgui_panels_test`; the editor binary's own code (`main.cpp`, its drawing) runs in no test.
  - `src/tools` 30.8 % — the CLI tools, run as subprocesses by ten tests (`cli_contract_test`, `build_layout_test`, `content_mount_test`...); `engine_host`, `input_ab`, `scene_resave` and most of `engine_project` run in none.
  - `src/render/diag` 48.3 % — `render_diag_test` alone.
  - `src/runtime/platform` 59.4 % — 57 tests include it, almost all headless: the window paths run only in the `gui` tests, which the unit lane does not include.
  - `src/runtime/input` 66.8 % — 15 tests; the device paths (`eng_sdl3_window_input_test`) need a window.
  No gate: a threshold is the owner's call. Under coverage, `jobs_fuzz_test` failed 1 run in 10 alone (a job never ran; once a wait never returned): see the log line after this one.
- 2026-12-16 `jobs_fuzz_test` under coverage, alone: 2 of 30 runs failed (one "a job submitted to sleeping workers never ran", one "no progress for 20 s in a fuzz round"); the normal build 0 of 40. Not proven a defect; recorded in `docs/process/open-questions.md` (CI) against `src/core/jobs/jobs_native.cpp`.
- 2026-12-17 The `jobs_fuzz_test` failures did not come back: the coverage build passed 60 of 60 idle and 60 of 60 with every core busy. Every earlier failure ran beside the coverage report's own llvm-cov, with 3 GB of disk free (so little room to swap), and the earlier "alone" runs were not. The worker and waiter wake-ups (`jobs_native.cpp` `wake`/the park, `jobs_shared.cpp` `notifyWaiters`/`parkWaiter`) each fence on both sides and notify under the mutex: no lost wake-up found. Open question kept, narrowed; not a defect without a reproduction.
