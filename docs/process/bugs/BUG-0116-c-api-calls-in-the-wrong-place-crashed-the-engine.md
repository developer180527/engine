## BUG-0116 — C API calls made in the wrong place crashed the engine
- found:     2026-12-03
- status:    fixed
- class:     logic
- where:     src/capi/eng_capi.cpp, src/capi/eng_world.cpp, include/eng/eng_engine.h, include/eng/eng_world.h
- symptom:   an adversarial pass over the C API under ASan and UBSan found six calls that crashed, or were accepted and crashed later:
  1. `fixed_step_seconds` NaN was accepted by engCreateWorld.
  2. engStepWithDelta called from inside a system recursed until the stack overflowed.
  3. A step with a query iteration open aborted in flecs ("cannot call progress while world is deferred").
  4. engDestroyEngine with an iteration open aborted in flecs ("call defer_end before destroying world").
  5. engDestroyEngine from inside engRun's frame callback: engRun then read the freed engine (heap-use-after-free).
  6. A component of 2 GiB or more registered, then flecs aborted on its int32 sizes ("illegal conversion"). Sizes just under that allocated gigabytes of defaults and stalled for tens of seconds.
- cause:     engDestroyWorld already refused while a system ran or an iteration was open, but nothing else checked. engInternalWorldBusy existed and was unused. engRun had no guard against its engine being destroyed under it. The fixed-step test was `fabs(x - 1/60) > 1e-9`, which NaN fails, so NaN passed. engRegisterComponent had no upper limit on size.
- fix:       engStepWithDelta (so engStep too) returns ENG_ERROR_REFUSED while a system runs or an iteration is open. engDestroyEngine is refused, with the reason in engGetLastErrorMessage, in those cases and while engRun runs; a nested engRun is refused. The fixed-step test is written so NaN fails it. A component is at most 16 MiB, documented on EngComponentDesc.size.
- pinned-by: tests/eng_api_misuse_test.cpp
- lane:      unit
- proof:     before the fix the test failed on cases 1 and 2, then aborted in flecs on case 3. With each fix removed on its own: the destroy-while-busy check gives flecs' world.c:1300 abort; the engRun guard gives SIGSEGV (rc 139, the use-after-free); the size cap fails three cases. All six pass with the fixes.

**Not decided here** (found in the same pass; each behaves as its header says, or the header says nothing):
- No WRONG_THREAD check on the general API: engCreateEntity, engStepWithDelta and engPumpEvents all return OK from another thread. The header says "call engine functions from this thread"; it is not enforced.
- A second engine can be created in one process.
- engSetComponent adds a component the entity lacks (an upsert, not documented).
- Field layout: an f32 at offset 1 (misaligned) is accepted.
- Garbage bytes for core.Transform, core.MeshRenderer and core.CharacterController are accepted, and headless steps survive them.
- A blob handle that is not live, written into a blob field, is silently stored as 0.
- engPlaySound before the audio device is live returns OK with sound 0, and nothing is logged.
