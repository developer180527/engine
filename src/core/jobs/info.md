---
status: as-built
tier: hardened
verified: 2026-12-19
covers:
  - src/core/jobs/
tests:
  - tests/jobs_test.cpp
  - tests/stress_jobs.cpp
  - tests/jobs_fuzz_test.cpp
  - tests/jobs_torture_test.cpp
  - tests/jobs_lifecycle_test.cpp
  - tests/torture/jobs_torture_host.cpp
  - tests/thread_qos_test.cpp
---
# engine::jobs — the engine-wide task scheduler

One worker pool for the whole engine, spawned once at `EngineRuntime::init`
(`jobs::init`), torn down in `shutdown()`. Thread creation is a boot event,
never a frame event — this subsystem exists so the frame loop makes no
threading syscalls (workers spin-then-park only when truly idle).

## Threads the engine did not start (BUG-0003)

A kit's or a provider's thread has no slot. Its jobs go to shared, locked
injection queues that every worker also takes from: no registration, no limit
on how many such threads there are. (BUG-0003 was enkiTS, the backend before
2026-11-14, giving every unknown thread the main thread's slot.) `stress_jobs`
case 2 holds the promise that any thread may call `jobs::run`.

## `run()` is not always asynchronous

A full queue, or a heap with no room for the job, and the submitter runs it
itself (`Stats::inlineRuns`; `runIo` likewise; what did go in a queue is `Stats::queued`, run by whoever took it); with no pool (headless tools, early boot, or once
`shutdown()` has begun) everything runs inline, as a job: its own scratch scope,
and a throw ends the process with or without a pool. A caller that must not re-enter itself defers around it, as
`JoltJobsAdapter` does (BUG-0055).

## Starting and stopping (BUG-0204..0228)

`init()` is all or nothing. `shutdown()` runs only on the `init()` thread outside
a job. A thread with no slot registers (`Admission`) before it touches the
queues, so shutdown never frees what it is using, and pool work it takes (a
stolen job, its parallelFor's ranges, and any admitted call it runs itself: a
full queue, no memory, a parallelFor too small to split) is counted while it is
admitted (`ForeignJob`, BUG-0268), and so is inline I/O begun before the I/O
lane closes (BUG-0269): shutdown returns only when that is done, and what
such a job (or an I/O-lane job) queues meanwhile is queued and drained, not run
inline, so a self-chaining job cannot recurse its stack away. Unpumped
main-thread callbacks are dropped last, in bounded rounds (a self-requeuer is set
aside, never run); with no pool, `engineJobsOnMain` off the main thread waits for
its pump. `pumpMain()` is re-entrant and a throw replays nothing.
`jobs_lifecycle_test` holds each (`submit_vs_shutdown` is the ASan/TSan case).

## Workers are classified for the OS scheduler

Workers start through `engine::threads::start(qos::Class::Initiated)` (8 MB of
stack on every OS, BUG-0231), one step
below the main thread's `USER_INTERACTIVE`: a dozen threads all at the top class
is how a process starves its own main thread. `pthread_create` does not inherit
the creating thread's class; it gives `QOS_CLASS_DEFAULT`, below the main
thread, measured at a 14.5x per-thread disadvantage under contention. A thread
the engine did not start keeps its owner's class (`thread_qos_test` section 4).

## exit() with the pool up (BUG-0117, BUG-0119)
A program may call `exit()` without shutting the engine down, from any thread.
`init` registers an atexit handler once. On the main thread, outside any job,
it runs `shutdown()`. Anywhere else it leaves the threads alone: a join could
wait for the very job that called exit(). The pool's and the I/O lane's
mutexes, condition variables and thread lists are never destroyed
(`detail::Immortal`), because a joinable thread's destructor aborts and glibc's
condition variable destructor waits for sleepers for ever. Pinned by
`tests/jobs_exit_test.cpp` and `tests/eng_exit_without_destroy_test.c`.

## Tests, and why `hardened`

| test | lane | what it holds |
|---|---|---|
| `jobs_test` | unit | the FUNCTIONAL contract on a quiet pool: run/wait, a handle stashed across sweeps (audit C.5, previously a UAF), the default handle, parallelFor coverage, onMain ordering, drainMain, handles outliving shutdown |
| `stress_jobs` | stress | the same facade under CONTENTION: sustained churn, external threads (BUG-0003), nested waits, work distribution, exact parallelFor coverage on a saturated pool, and the main-thread channel under load |
| `jobs_native_torture` | unit | absurd and exotic use, one process a case (`tests/torture/jobs_torture_host.cpp`, run by `scripts/native_torture.py`): extreme counts and grains, deep nesting, million-job floods, self-chaining through shutdown, every call from every thread, the kit API; a witness frame of checked work must survive each |

`stress_jobs` is written against `jobs.h` alone: it reads no thread number,
counts no workers against `hardware_concurrency`, and never assumes a wait runs
work on the waiting thread. It is the acceptance gate for any backend: one that
fails names the property it broke instead of surfacing as a hang later.

It carries `test_watchdog`, because the headline failure here is a livelock and a
livelock's natural symptom is ctest killing the test at 600 s with no output. The
watchdog fires first and names the phase.

Default run is a CI smoke size (~0.5 s). `./stress_jobs 5000` is the soak.

## Measured on six platforms

`perf.yml` (run 47264891486, 2026-12-04): medians of five runs (Android three,
`--quick`). GitHub's runners are shared VMs: read each column for its range,
never against another column. Allocations per `run()` are 0.787 with 20 000
held and 0 in steady state everywhere.

| | macOS arm64 | Linux x64 | Linux arm64 | Win x64 | Win arm64 | Android x64 (emulator) |
|---|---|---|---|---|---|---|
| task threads; compiler | 3; clang 21 | 4; gcc 15.2 | 4; gcc 13.3 | 4; MSVC 19.52 | 4; MSVC 19.52 | 4; clang 21 |
| `run()`, one thread / four, ns/job | 266 / 273 | 279 / 301 | 306 / 302 | 429 / 284 | 281 / 284 | 133 / 209 |
| `parallelFor`, 64 small items, µs | 74.6 | 258 | 84.6 | 168 | 85.3 | 174 |
| `parallelFor`, 4M floats, ms | 1.85 | 3.73 | 0.94 | 2.13 | 0.65 | 2.4 |
| frame every 4 ms, median / worst, ms | 0.89 / 3.9 | 1.75 / 2.06 | 0.49 / 0.63 | 0.61 / 1.21 | 0.46 / 1.4 | 0.73 / 0.85 |
| CPU over the paced run, % of a core | 15 | 124 | 46 | 20 | 14 | 63 |
| CPU while idle, ms per 500 ms | 0.05 | 0.04 | 0.04 | 0 | 0 | 0.03 |
| first job to a worker, with `frameBegin`, µs | 3.1 | 0.76 | 0.86 | 1.7 | 2.0 | 28.6 |
| paced frames no worker joined, of 150 | 1 (0 to 4) | 0 | 0 | 0 | 0 | 0 |

macOS's frames with no worker and 23 ms worst frame are the runner, not a lost
wake-up: on an M4 Pro with the same 3 task threads, 20 runs had none idle, and
19 of 20 had some with all 12 cores kept busy. Linux x64's 124% is work, not
spinning (4% of a core spins): that runner's frame takes 1.75 ms of four
threads.

Decision: the job system is the engine's own (DR-0036). `jobs.h` describes the scheduler.
