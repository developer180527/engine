---
status: plan
id: WO-080
title: The core measured and fuzzed in CI on six platforms — Windows and Linux on x64 and arm64, macOS arm64, Android
program: process
priority: P1
size: S
state: parked
parked-until: a week of passing Android perf runs from 2026-12-05 (run 47486840386); then continue-on-error comes off
depends: []
touches:
  - .github/workflows/perf.yml
  - tests/corebench/CMakeLists.txt
  - tests/corebench/summarise.py
  - tests/jobs_bench.cpp
  - tests/corebench/android_run.sh
  - src/core/jobs/info.md
source: owner 2026-11-14; docs/plans/farm-and-perf-ci.md §2
---
## Why
The new job scheduler (WO-078) was measured on one Mac. Its numbers and its fuzz proof have to hold on every platform the engine ships to, and the measurement has to run without anyone remembering to.

## Done when
- [x] `perf.yml` green on all five desktop legs: both backends fuzzed, `mem_test` passing, five interleaved benchmark runs per backend uploaded
- [ ] the Android leg green (arm64-v8a built, x86_64 run on the emulator), then its `continue-on-error` removed
- [x] the first run's summary table copied into `src/core/jobs/info.md` beside the macOS numbers, with the core counts of each runner
- [x] anything the first run finds on a platform fixed, or recorded here with the reason it waits

## Contract
Nothing: a new workflow and a standalone project; the engine build is untouched.

## Not in scope
Engine-level benchmarks and absolute baselines: the home server's job (WO-081 to WO-084), because shared runners are too noisy for them.

## Log
- 2026-12-05: `perf.yml` has been green on all six legs since 2026-12-03 (run 47264891486, 4cfc8b4). The Android greens proved nothing: the emulator action runs each `script:` line as `sh -c` without pipefail, so `adb shell jobs_fuzz_test | tail -n 3` passed whatever the test did (a program printing PASS then exiting 139 piped that way exits 0). `tests/corebench/android_run.sh` runs the tests, reads each exit code back from the device, and fails on a crash, a failure or a lost device (all three tried with an adb stand-in). The desktop legs were sound: `shell: bash` is pipefail. The week of greens for dropping `continue-on-error` starts at the first run with the script.
- 2026-12-05: the table (run 47264891486) is in `src/core/jobs/info.md`, one column per platform with its task threads; the enkiTS-era sections there are rewritten for the native scheduler. "Both backends" is one since WO-079 removed enkiTS. Two findings, neither a fault: macOS's frames with no worker (median 1, up to 4) are the shared runner, since an M4 Pro at 3 task threads shows none idle and some in 19 of 20 runs with every core busy; Linux x64's 124% CPU is work (4% spinning) on a slower runner. Open: Android, a week green with `android_run.sh` (the first: run 47486840386, 2026-12-05), then `continue-on-error` off.
