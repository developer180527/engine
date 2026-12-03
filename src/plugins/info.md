---
status: as-built
tier: working
verified: 2026-12-03
covers:
  - src/plugins/
tests:
  - tests/providers_test.cpp
  - tests/stress_physics.cpp
  - tests/script_time_limit_test.cpp  # a call that runs too long is stopped
  - tests/determinism_gate_test.cpp   # the physics tier pins the contact sort
  - tests/collision_events_test.cpp   # contacts reach scripts; no archetype churn
  - tests/physics_authority_test.cpp  # kinematic movability, character rotation, teleport
  - tests/physics_capacity_test.cpp   # nothing until content; grows; events survive a rebuild
---
# Plugins

## Purpose
Engine subsystem implementations behind the `IEnginePlugin` interface
(`src/runtime/plugin.h`): physics, scripting, audio. Registered with the
runtime's `PluginRegistry`. Which ones is project data: `stock_providers.cpp` is
the build's one list (kind, name, factory, registered by explicit calls), and
`addProviders()` (`stock_plugins.h`) adds the chosen ones or refuses an unknown
name by name (WO-076). Every kind has a `none` provider, audio included
(`null_audio_plugin.h`). Each provider has a manifest beside it,
`<kind>-<name>.provider.json`, and is registered only where CMake built it
(`engine_providers_built.h`; [provider-manifest.md](../../docs/reference/provider-manifest.md),
WO-085). Jolt and miniaudio are linked through their provider's INTERFACE
target, not by the runtime itself.

**Providers are kept apart** (WO-087). The registry creates each with one
`providers::ProviderContext`: the project's roots, the runtime's ScriptHost and
the engine's debug-draw collector. Beyond that a provider uses only core's
services (mem, jobs, the log). Audit rules PROV-01 and PROV-02 check that no
provider includes another provider's files or the runtime's internals.
`JoltPlugin::setDrawBodies` draws body bounds into the engine's collector,
whichever renderer runs. The SDK's documented direct form
(`std::make_shared<LuaScriptPlugin>()`, `include/engine/plugins.h`) still works:
made with nothing, a provider takes the same few things from the `RuntimeContext`
it is attached with.

## Plugin vs Kit (same interface, different deployment)
`IEnginePlugin` is just the lifecycle hook — both built-in subsystems and
external Kits implement it. They differ only in *where they live and how they
load*:
- **Plugin** (this directory) — ships in-tree, compiled *into* `engine_runtime`,
  registered statically at boot.
- **Kit** — its own repo, compiled as a `.so` module, loaded dynamically from
  `project.json` at Play by `KitHost` (`src/runtime/kit_host.h`) over the
  module contract `include/engine/game_module.h`.
Both run through the same `PluginRegistry` broadcasts.

## Implementations
- **`JoltPlugin`** (`jolt_plugin.h`) — JoltPhysics, through
  `EnginePhysicsProviderV1` since WO-074 part 2 (DR-0038). It is
  `PhysicsPlugin` (`src/physics/physics_plugin.h`, the engine's side, with no
  Jolt) bound to the Jolt provider (`src/physics/jolt_provider.cpp`, the
  simulation, with no flecs). It adds only the Jolt capacity tiers, read
  through the provider's stats.
  - **What `PhysicsPlugin` does:**
    - creates bodies and characters from `RigidBody` and
      `CharacterController` at Play and mid-play;
    - steps at a fixed 60 Hz;
    - writes poses back as marked writes;
    - writes the world's `ContactStream` and each body's `CollisionEvents`
      in `onPostPhysics` (WO-052);
    - implements `IPhysicsService` for scripts.
  - **The paragraphs below** describe behaviour that is unchanged. Where it now
    lives:
    - capacity, rebuilds, sleep state, the contact mutex and re-report
      suppression: in the provider;
    - `CollisionEvents` without churn, the sort scripts observe, and the
      ordered maps: in `PhysicsPlugin`.

    The contact sort is by self, then substep, then other, an end before a
    begin within a substep (WO-052). The Jolt-side maps are keyed by provider
    handle, which is creation order.

  **Every Jolt allocation goes through `mem::` at 16-byte alignment, grow
  included.** `JPH::Allocate` and `JPH::Reallocate` both land in the Physics
  heap, and Reallocate passes 16 to `mem::realloc(p, n, 16)`: Jolt grows
  arrays of 16-byte types (`CharacterVirtual::Contact`) that way, and at the
  8 bytes realloc used to give, SSE code segfaulted on x86-64 (BUG-0068).

  **Capacity grows with content (WO-050), and overflow is reported (WO-048).**
  Nothing is allocated until the first body or character: an empty or 2D
  game holds 0 bytes of physics (it was 78 MB, when WO-048 sized the world for
  65 536 bodies with a 64 MB temp allocator at simulation start). The world is
  then sized from the content (bodies, and contacts from the MOVABLE count: 8
  constraints and 16 pairs per movable body, 2x WO-048's measured pile
  density) and REBUILT larger when the content outgrows it, since Jolt cannot
  resize a PhysicsSystem: bodies re-added in creation order with their
  velocities and sleep state, characters re-created. Growth is proactive
  because Jolt asserts on any update error where asserts are on; where they
  are off, a step that still overflows grows the world for the next one. The
  temp allocator has a malloc fallback, so an underestimate is a malloc, not
  the `std::abort()` WO-048 sized against. Collision events survive a rebuild:
  a touching-pair set drops the re-reports of contacts that never ended, and
  reports the end of any that did not come back. Sleep state matters there:
  in this Jolt a body going to sleep reports its contacts as ended, so waking
  it in a rebuild would read as new contacts (measured, then fixed). Decision
  record: DR-0011. `reportUpdateErrors` still logs each overflow kind once;
  `updateErrorSteps()` counts the steps that dropped contacts.

  **Collision events are published with no structural change per tick.** A
  body gets `CollisionEvents` at its first contact and keeps it; each step its
  counts are rewritten, and only the bodies the last step wrote are zeroed
  (WO-052). Setting it on bodies with events
  and removing it from the rest moved each jostling body between archetype
  tables twice per tick (sim_profile: `Sim.post` 443 us at 2 000 bodies, now
  11 us). `collision_events_test` pins both delivery to scripts and the
  absence of churn.

  **Contacts are SORTED before they reach scripts.** `OnContactAdded`/`Removed`
  run on Jolt's worker threads and push under a mutex, so arrival order is a
  race — and that order became the order of `CollisionEvents::entered`, which
  scripts iterate. Sorted in `PhysicsPlugin::flushCollisionEvents` (now by
  self, substep, other and kind, WO-052; it was a normalised `(min, max,
  began)` key, which would have put a pair's end before its begin across two
  substeps) and in the provider before it resolves them, at the source and
  deliberately not in the
  determinism hasher: a defensively-sorting digest would have hidden this while
  gameplay still observed it (BUG-0054). `determinism_gate_test`'s physics tier
  pins it — removing the sort diverges at tick 0 on both comparisons.

  **That mutex is kept, measured (WO-049).** It is taken only when a contact
  starts or ends. With the piles settling (BUG-0071), `sim_profile` at scale 2
  makes 27 of those per tick, and a sampling profile finds 0 samples waiting
  on it. Per-thread buffers were planned when a broken scene made 3 100 per
  tick. They would buy nothing now.

  **`unordered_map` is not the non-determinism people assume it is** (measured
  2026-09-08, correcting the claim `3dc1f47` made when it changed these). libc++'s
  `std::hash<uint64_t>` is unseeded identity, so the same keys inserted in the
  same order give the same iteration order, run to run and process to process.
  `PhysicsPlugin::m_bodies` and `m_chars` are `std::map` anyway — an ordered map's
  sequence is a function of the live key set rather than of insertion history,
  which is what Jolt's `Architecture.md` asks for around BodyID recycling — but
  that is prior art plus robustness, **not** something the gate measures.
  Reverting either leaves it green. The lookup-only maps (the provider's
  `byJoltId`, the plugin's `m_charState`) stay hashed.

- **`JoltJobsAdapter`** (`src/physics/jolt_jobs_adapter.h` since WO-074, reached through `EnginePhysicsHostServices`) — Jolt's `JobSystem` on the
  engine worker pool, so physics does not oversubscribe cores against
  animation and loading. Three things about it are load-bearing:
  - **`jobs::run` is not always asynchronous.** (The native scheduler has the
    same property: a full queue makes the submitter run the job. What follows
    was found on enkiTS and holds for both.) enkiTS runs a task inline on
    the submitting thread when that thread's pipe is full, and Jolt spawns
    collision jobs from inside collision jobs, so under contention a Jolt job
    started on a thread already running one — tripping `JPH::BodyAccess`'s
    thread-local `JPH_ASSERT(velocity == EAccess::ReadWrite)`, or silently
    breaking that guarantee with asserts off (BUG-0055). `QueueJob` now defers
    while nested; `Barrier::Wait` executes anything still deferred, and
    `Job::Execute` is CAS-guarded so running it twice is safe.
  - **The nesting probe wraps the job FUNCTION, not our lambda**, because
    `Barrier::Wait` executes jobs directly on the waiting thread and we do not
    control that call site. It costs one `std::function` construction per job:
    measured 68 ns, ~57 jobs/tick, ~3.9 µs/tick — about 0.24% of the physics
    step in a Debug build. Kept at that price; the free alternative covers only
    the jobs our pool runs, which is not where the bug was.
  - **Locks, measured (WO-049).** `flushDeferred` runs after every job and
    used to lock just to find the deferred list empty. An atomic count now
    skips the lock, and its waits fell from 79 to 13 samples in a sampling
    profile. The mutex waiting that remains (about 2% of busy thread time) is
    Jolt's own barrier semaphore, a mutex plus a condition variable on
    non-Windows platforms, in vendored code. It is left alone: replacing it
    means our own barrier.
  - **Destruction is drain-or-leak, decided by the owner.** `QueueJob` is
    fire-and-forget, so `onSimulationStop` calls `drain()` *before* tearing
    down the `PhysicsSystem`, and on a 30 s stall it leaks the adapter rather
    than freeing a job list under a running job. Aborting there would kill the
    editor and the user's unsaved scene; the destructor still aborts, but only
    as the unreachable end of the road when an owner skipped `drain()`.
    **The leak does not make a stalled job safe** — it keeps the `Job` and its
    free list alive, but that job also reaches `m_physics` and a
    `PhysicsUpdateContext` that died with `PhysicsSystem::Update`'s stack frame.
    A 30 s stall is already undefined behaviour; leaking removes one dangling
    pointer of several, and is chosen for being survivable long enough to save,
    not for being correct.
- **`LuaScriptPlugin`** (`lua_script_plugin.h`) — all script code, method lookup included, runs under
  `lua_pcall`; hostile scripts are tested by `scripts/script_torture.py` (WO-108) — sandboxed Lua 5.4
  (no io/os/package/debug). Each `ScriptComponent` entity gets an instance
  table; lifecycle `onStart/onUpdate/onDestroy`; modules cached per path and
  cleared on Stop so Play reloads edited scripts. A call longer than the project's
  `scripting.timeLimitSeconds` (2; 0 is off) is stopped, with every instance of its
  script, until the next reload (`script_watchdog.h`; time paused in a debugger
  counts). Scripts cannot make finalizers (`__gc`).
  FFI driven by MetaRegistry
  component schemas.
- **`AudioPlugin`** (`audio_plugin.h` + `audio_impl.cpp`) — miniaudio
  engine; implements `IAudioService` for scripts.
  **The device starts on a JOB, not on the main thread.** Profiling
  `engine_host --frames 1` put 585 of 1 722 main-thread samples — ~536 ms, 34% of
  startup — inside `ma_engine_init`, all of it BLOCKED in `ma_device_start` ->
  CoreAudio's `HALB_IOThread::StartAndWaitForState`. The main thread was waiting for
  an audio device before the first frame could be drawn, which nothing on screen
  depends on. `ma_engine_config::noAutoStart` + `jobs::run` moved it off the boot
  path (startup 2.60 s -> 1.16 s); `m_ready` flips only once the device is live, so
  a sound requested in that window no-ops exactly as it would if audio had failed.
  Every reader checks `m_ready` (acquire) before it touches the device pointer the
  job wrote; the other way round is a race (BUG-0091).
  `onDetach` waits on that job before `ma_engine_uninit` — safe only because
  `EngineRuntime::shutdown` detaches plugins BEFORE `jobs::shutdown()`. Do not
  reorder those two.
- **`NullPhysicsPlugin` / `NullScriptPlugin`** — stand-ins that draw a
  "not installed" editor panel; useful as minimal plugin examples.
  `NullPhysicsPlugin` is deliberately NOT `PhysicsPlugin` over the null
  provider: that would publish a physics service and take ownership of every
  dynamic body's pose, and a project that names "physics: none" must behave as
  it always has (WO-074's contract). The null provider is the floor the
  conformance suite holds providers to.

## Rules
- `onAttach(RuntimeContext&)` — capture services, allocate global state.
  The game world does NOT exist yet.
- Game-world pointers are valid only between `onSimulationStart` and
  `onSimulationStop`.
- Per-frame order is guaranteed: `onUpdate` (all plugins) → `onPhysicsStep`
  (all) → `onPostPhysics` (all).
- Editor UI goes through `IEnginePlugin::onEditorUI()`, drawn with the
  `engineUi*` facade (`include/engine/engine_api.h`) — never ImGui directly.
  The editor registers an ImGui backend; hosts without a UI surface no-op. This
  keeps plugins/kits free of any ImGui/editor dependency (works in `engine_host`
  too). (`IEditorPlugin` is retired.)
- A plugin resolves content against the PROJECT's roots, never the working
  directory. With no project (a code-first C API engine, a test, a tool) there
  is no content: the Lua plugin runs no autorun scripts then. Its empty roots
  used to make `scripts/autorun` a relative path, so any program started from a
  folder holding one ran it (WO-070; `eng_step_test` §2b).

## Future Work
- Split plugin headers into backend (runtime-clean) + editor UI parts.
- Service locator instead of concrete plugin types in script bindings.

## Who may move a physics entity (2026-09-09)

Stage 3a of the command architecture closed three defects that a
Transform-permission model could not have reached, because each was a *missing
operation* rather than an unauthorised one.

**`pushEcsToPhysics` carries the two things physics does not own into the
backend.** Since WO-074 part 2 it runs once a frame, before the substeps. The
provider KEEPS a kinematic target until it changes and drives every substep to
it, which is the per-substep push below moved inside the provider. The
overshoot argument still holds there.

- **Kinematic bodies are driven from the ECS `Transform`** via `MoveKinematic`
  (BUG-0058). Nothing in the tree had ever driven a kinematic pose — no
  `MoveKinematic`, no `SetPositionAndRotation` — so moving platforms, lifts and
  doors were unbuildable, silently. Per *substep* and not per call: MoveKinematic
  reaches its target by setting a velocity over the substep's dt, so pushing once
  and stepping four times would overshoot by three. `MoveKinematic` rather than
  `SetPosition` because the implied velocity is the point — it is what pushes
  dynamic bodies riding the platform.
- **A character's ECS rotation is pushed into `CharacterVirtual::SetRotation`**
  (BUG-0059). The controller holds its own `mRotation` feeding
  `GetWorldTransform`, `GetTransformedShape` and the shape offset, and nothing
  had ever set it: the visual turned and the capsule did not. Pushed **in** and
  never read back, so rotation stays gameplay-owned and kits are unaffected.
  **Only the turn about the controller's up axis is pushed** (the swing-twist
  twist about `GetUp()`), and the first version got this wrong: it pushed the
  full rotation, so a player looking up tilted its own collision capsule and
  clipped its head through walls. A character body is upright by design; pitch
  and roll belong to the camera. See BUG-0059's follow-up.

**`writeBackTransforms` now returns for anything that is not `Dynamic`.**
Kinematic is gameplay-owned in *both* directions — writing the physics pose back
would round-trip gameplay's own value through a velocity integration that does
not land exactly on its target (measured: 5.0 comes back as 4.99999952). The
plan's authority table had Kinematic as physics-owned; implementing it is what
showed that was wrong. Decision record: DR-0001.

**A marked write (WO-072).** `writeBackTransforms` and
`writeBackCharacters` still write every pose, but report to the change stream
only the bodies whose pose MOVED. A sleeping body's pose does not, so resting
bodies are not reported and the renderer re-uploads nothing for them
(`change_stream_test` §6, which turns red if the mark is removed). Writing
every body is kept because a sleeping child's local pose depends on a parent
that may move.

**Teleport is the pose change gameplay *is* allowed to make** (BUG-0057). A raw
`Transform` write on a dynamic body is still discarded, deliberately — physics
owning the pose is what makes the simulation single-authority — so the fix was to
give the intent a name rather than to let the write through. `Cmd::Teleport` is
atomic across three things a Transform write cannot coordinate: the body pose,
the ECS `Transform`, and `PrevTransform`. That last one matters more than it
looks: `PrevTransform` is snapshotted at the top of the fixed step, so without
moving it the renderer interpolates across the gap and draws the entity *sliding*
to its destination. Velocity is cleared in both branches, and the character
branch subtracts `footOffset` because a `CharacterVirtual`'s reference point is
the feet.

Reaches Lua (`entity:teleport`) and the C++ `ScriptHost`. **Not the frozen C
ABI** — `EngineApiPhysicsV1` is layout-frozen, so a native kit cannot teleport
until `EngineApiPhysics2V1` is appended in stage 3b.

**2026-11-14.** The audio device start runs on the job system's I/O lane
(`jobs::runIo`), not the pool: it blocks for about half a second in the OS.
