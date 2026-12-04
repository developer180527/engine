---
status: as-built
tier: hardened
verified: 2026-12-03
covers:
  - src/core/jobs/
tests:
  - tests/jobs_test.cpp
  - tests/stress_jobs.cpp
  - tests/jobs_fuzz_test.cpp
  - tests/jobs_torture_test.cpp
  - tests/thread_qos_test.cpp
---
# engine::jobs — the engine-wide task scheduler

One worker pool for the whole engine, spawned once at `EngineRuntime::init`
(`jobs::init`), torn down in `shutdown()`. Thread creation is a boot event,
never a frame event — this subsystem exists so the frame loop makes no
threading syscalls (workers spin-then-park only when truly idle).

## External threads must claim a slot (BUG-0003)

Threads the engine did not spawn — kit threads, and the audio provider's, which
the ABI explicitly hands `parallelFor` and tells to decode on — must be
registered with the backend before they touch it. enkiTS indexes per-thread state
by thread number and returns **0** for any thread it does not know, which is the
same slot as the **main thread**. Two threads driving one slot corrupt the
per-thread pipe.

The symptom was a **livelock**, it reproduced about one run in five *under TSan
and never without it*, and the fix is `ensureThreadRegistered()`: a
`thread_local` slot claimed on first use and released on thread exit, guarded on
`g_init` so a thread outliving `shutdown()` cannot touch a dead scheduler. When
no slot is available the call runs **inline** — slower for that caller, correct
for everyone — rather than falling back to slot 0.

This is a hard constraint on the FTL swap and not an enkiTS quirk to leave
behind: a fiber scheduler needs a thread to be fiber-ready before it can run or
wait on tasks, so *"any thread may call `jobs::run`"* is a facade promise the new
backend has to keep deliberately rather than inherit. `stress_jobs` case 2 is
that promise, tested.

## `run()` registers AFTER queueing, not before (BUG-0056)

The order of these two statements in `jobs::run` is load-bearing:

```cpp
g_ts.AddTaskSetToPipe(task.get());     // FIRST
{ lock; g_inflight.push_back(task); }  // then register
```

`g_inflight` exists to keep a pending block alive for callers who discard the
handle — which is most of them. `pumpMain()` sweeps it by asking
`GetIsComplete()`, and in enkiTS that is `m_RunningCount == 0` where the counter
**starts at zero**. So a task that has been constructed but not yet queued reads
as *complete*.

Registering first therefore admitted a block in a state where the sweep's test
was meaningless, and a sweep landing between the two statements dropped the
registry's reference to a job that had not run yet. The caller then discarded
the handle, the refcount hit zero, and the block was freed while sitting in the
pipe — `ENKI_ASSERT(GetIsComplete())` in `~ICompletable`, or a use-after-free
with asserts off.

**`run()` is also not always asynchronous**, which is the related thing to know
before using it: `SplitAndAddTask` executes a task inline on the submitting
thread when that thread's pipe is full. `JoltJobsAdapter` has to defer around
that (BUG-0055), and any caller that must not re-enter itself does too.

## Workers are classified for the OS scheduler

`init()` installs `cfg.profilerCallbacks.threadStart`, which enkiTS calls **on
each new worker** as its first act inside `TaskingThreadFunction`. It sets
`engine::qos::Class::Initiated` — one step below the main thread's
`USER_INTERACTIVE`, because eleven threads all claiming the top class is how a
process starves its own main thread.

This is necessary rather than decorative: **`pthread_create` does not inherit the
creating thread's class.** It produces `QOS_CLASS_DEFAULT` (21), a real value one
step *below* the main thread's 33, so without the hook the entire pool ran
demoted by omission. Measured at a 14.5x per-thread advantage under contention;
invisible on an idle developer machine and material on a four-core laptop.

Two constraints on any backend swap:

* the hook must run **on** the worker thread, not on the spawner — every
  platform primitive underneath is self-scoped;
* **external threads must keep their owner's class.** A registered kit or
  provider thread never enters `TaskingThreadFunction`, so it is never
  reclassified, and `thread_qos_test` §4 pins that. Silently retuning somebody
  else's decode thread is the same action-at-a-distance the external-slot design
  exists to avoid.

`SafeCallback` in enkiTS is a plain null check with no profiling-build guard, so
this fires in every configuration — verified in
`third_party/enkiTS/src/TaskScheduler.cpp:258`.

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

`stress_jobs` is written against `jobs.h` and **never against enkiTS** — it reads
no thread number, counts no workers against `hardware_concurrency`, and never
assumes a wait runs work on the waiting thread. That makes it the **acceptance
gate for the FTL swap**: a backend that passes it is behaviourally compatible,
and one that fails names the property it broke instead of surfacing as a hang in
animation three weeks later.

It carries `test_watchdog`, because the headline failure here is a livelock and a
livelock's natural symptom is ctest killing the test at 600 s with no output. The
watchdog fires first and names the phase.

Default run is a CI smoke size (~0.5 s). `./stress_jobs 5000` is the soak.

Decision: the job system is the engine's own (DR-0036). `jobs.h` describes the scheduler.
