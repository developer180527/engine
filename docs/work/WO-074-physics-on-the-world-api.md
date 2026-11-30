---
status: plan
id: WO-074
title: Physics as a provider behind a C table — Jolt and the null provider implement EnginePhysicsProviderV1, the engine keeps the sync with the world (DR-0038)
program: providers
priority: P1
rank: 6
size: L
state: done
done: 2026-11-30
evidence: CI run 46223062795 (6856256), full matrix green incl. Windows arm64; stress_physics 1.52 -> 1.46 ms/step (Release, 7 alternating runs); physics_conformance_test and physics_authority_test section 6 each caught their deliberate breaks
depends: [WO-073, WO-076]
contracts: [engine-plugin, physics-provider]
touches:
  - include/engine/engine_physics_provider.h
  - src/physics/
  - src/plugins/jolt_plugin.h
  - src/plugins/null_physics_plugin.h
  - src/plugins/stock_plugins.h
  - tests/physics_conformance_test.cpp
  - tests/physics_authority_test.cpp
source: docs/plans/engine-architecture.md §8 steps 5 and 7; provider-abi.md §4.2; roadmap §2.8; DR-0029, DR-0035, DR-0038
---
## Why
Physics is the one provider that reaches into flecs directly (`jolt_plugin.h` takes `flecs::world`). It is the smallest real provider, so it is the first moved behind a contract.

**What it sees: DR-0038 (2026-11-29).** This order first said physics would read and write bodies through the world API. provider-abi.md §4.2 says a bulk-array seam, the engine keeping the sync. The owner chose the seam:
- `RigidBody`, `CharacterController` and `CollisionEvents` cannot cross a C boundary as they are (`bool`, `enum class`, `bx::Vec3`, `std::vector`);
- every provider would otherwise reimplement the same ECS sync.

The world API is proven for providers by the renderer contract (WO-075).

## Done when
- [x] `include/engine/engine_physics_provider.h`: `EnginePhysicsProviderV1`, by provider-abi.md's rules (fixed-width types, `structSize`, strides, handles, results)
  - bodies created from descriptions;
  - one array of writes and one `step` per substep;
  - only moved bodies and only begun or ended contacts read back;
  - batched raycasts;
  - capabilities, including determinism;
  - the character controller as an optional group;
  - stats.
- [x] Jolt behind it, in its own file, with no flecs and no engine C++ header: the grown-with-content capacity (WO-050), the rebuild that reports no contact twice, sleeping kept, the job pool and the Physics heap through host services
- [x] the null provider behind it too: bodies kept and never moved, no contacts, raycasts that miss, no character group
- [x] a conformance suite (`physics_conformance_test`) run on both, each answer it may give named
- [x] `JoltPlugin` is the engine side over the table, with no Jolt include, and the existing physics tests pass unchanged:
  - `physics_capacity_test`;
  - the determinism gate;
  - `collision_events_test`;
  - `physics_authority_test`;
  - `transform_authority_test`;
  - `sim_replay_test`;
  - `stress_physics`.
- [x] marked writes in use: only awake bodies' transforms are reported (WO-072's test, on the real plugin)
- [x] the per-step cost on the 2 000-box pile measured before and after, and recorded

## Contract
Nothing: projects that name `jolt` or `none` behave as today.

## Log
- 2026-11-29 — **Re-planned (DR-0038), in three parts:**
  1. **The table, Jolt and null behind it, the conformance suite.** Nothing
     in the engine uses it yet.
  2. **The switch.** `JoltPlugin` and `NullPhysicsPlugin` become the engine
     side over the table, and every existing physics test passes unchanged.
  3. **Closing out.** The marked-write test on the real plugin, the
     2 000-box measurement, the audit baselines, the docs.
- 2026-11-29 — **Part 1 of 3: the table, both providers, the conformance
  suite.**
  - **The header.** `include/engine/engine_physics_provider.h`, with its
    contract doc `docs/contracts/physics-provider.md` (provisional until
    part 2).
    - Fixed-width types; `structSize` on what is passed by pointer, read up
      to the caller's size; strides on every array.
    - Handles plus the engine's `userId` on every body, so poses and contacts
      come back keyed to entities.
    - Kinematic targets are kept until changed.
    - `readBodies` returns only the bodies that may have moved (awake before
      or after a step); `READ_ALL` returns every dynamic body. Reads are paged.
    - Contacts are begin and end rows.
    - Raycasts are batched.
    - Characters are an optional group.
    - Caps: SIMULATES, CHARACTERS, DETERMINISTIC.
  - **`src/physics/`.**
    - **`jolt_provider.cpp`** is JoltPlugin's simulation, moved: capacity
      growth (WO-050), the rebuild with sleep state and re-report
      suppression, the contact sort (BUG-0054), real-velocity kinematic
      moves (BUG-0058), twist-only character turns (BUG-0059). It includes
      no flecs and no engine C++ header; memory, jobs and the log come
      through host services.
    - **`null_physics_provider.cpp`** is the null provider.
    - **`physics_host_services.h`** is the engine's half.
    - **`jolt_jobs_adapter.h`** moved here from `src/plugins/`. It now
      submits through `EnginePhysicsHostServices`; the Job is the context, so
      a submission allocates nothing. `JoltPlugin` uses the same adapter and
      host services, and is otherwise unchanged in this part. All 22
      physics-related tests pass on it.
  - **Tests.** `physics_conformance_test` (unit) runs the same checks on
    both providers, held to their caps:
    - the table's shape;
    - refusals and stale handles;
    - stride-padded rows;
    - paging, and moved-only reads (a box falls, sleeps, then reads as
      unmoved);
    - teleports, impulses, kinematic targets kept;
    - raycasts;
    - no contact twice across a rebuild of 1 100 bodies;
    - bit-identical poses from two instances;
    - an 8-byte stats struct written to 8 bytes;
    - characters grounded, walking, holding only yaw.

    Breaking the re-report suppression, or pushing a character's full
    rotation, each failed it.
  - **Audit.** Moving the adapter removed a `src/physics <-> src/plugins`
    cycle. The edges `src/physics -> src/core` (host services over `mem`,
    `jobs` and the log) and `src/plugins -> src/physics` (the plugin uses the
    provider's files) are by design and baselined. The provider manifests
    list their new files and share the header.
  - **Next, part 2.** `JoltPlugin` becomes the engine side over the table and
    `NullPhysicsPlugin` the same over the null provider, with no Jolt
    include in `src/plugins/`. Open question for it: whether write-back
    stays "every dynamic body every step" (`READ_ALL`) or becomes moved-only.
    That depends on what `transform_authority_test` expects of a sleeping
    body that gameplay moved.
- 2026-11-29 — **Part 2 of 3: the engine on the table.**
  - **`src/physics/physics_plugin.h`.** `PhysicsPlugin` is the engine's side
    over any `EnginePhysicsProviderV1`, and includes no Jolt. It does what
    `JoltPlugin` did, kept literally:
    - spawns at Play and mid-play, with the two refusals;
    - the world pose from the hierarchy, and scale applied to the shape;
    - despawns in `std::map` order;
    - kinematic targets and character headings in;
    - 60 Hz substeps, at most 4;
    - every dynamic body written back on every call (`READ_ALL`), marked only
      when it moved;
    - characters written back with the foot offset, and `grounded`;
    - `CollisionEvents` without churn, sorted by the pair's entity ids;
    - `IPhysicsService` (impulse, velocity, raycast, teleport with the feet
      conversion, move, jump, grounded), and `characterRotation` from the
      last step.
  - **It lives in `src/physics/`, not `src/plugins/`.** It is the engine's
    half, which by DR-0038 calls flecs, and KIT-01 rightly flagged it as
    kit-facing code there.
  - **`JoltPlugin`** is now `PhysicsPlugin` bound to the Jolt table, plus
    Jolt's capacity tiers read through stats. The tiers are
    `src/physics/jolt_capacity.h`, shared with the provider rather than copied.
  - **Two additions to the table.**
    - `EnginePhysicsDesc` gets `bodiesHint` and `movableHint`, so a scene's
      spawn at Play sizes the world once, as the old pre-count did.
    - The Jolt provider optimises its broad phase at the first step, where
      JoltPlugin did it after the initial spawn.
  - **`NullPhysicsPlugin` is unchanged, on purpose.** Over the null provider
    it would publish a physics service and own dynamic bodies' poses, and the
    contract says "none" behaves as today.
  - **Tests.** All 25 physics-related tests pass unchanged:
    - `physics_capacity_test`, `collision_events_test`, the determinism gate;
    - `physics_authority_test`, `transform_authority_test`;
    - `sim_replay_test`, `sim_command_exec_test`, `stress_physics`;
    - `change_stream_test`, `provider_debug_draw_test`, `providers_test`.

    The full unit lane (146) and fuzz-regress (11) pass. Two deliberate breaks
    to `PhysicsPlugin` were caught:
    - not pushing kinematic targets failed `physics_authority_test`;
    - marking every dynamic body failed `change_stream_test`'s "sleeping
      bodies not reported", which is this order's marked-write item on the
      real plugin.
  - **Audit.** New by-design edges, baselined: `src/physics -> src/runtime`
    (the plugin interface, the script services) and `src/physics ->
    src/components`. No KIT-01 finding is new.
  - **Left for part 3:** the 2 000-box measurement before and after, the
    contract to `frozen`, and the docs (provider-abi.md's status line).
- 2026-11-30 — **Part 3 of 3: measured, frozen, done.**
  - **CI for part 2** (6856256): every leg green, Windows arm64 included,
    which a GitHub internal error had cancelled on part 1.
  - **The 2 000-box pile, before and after.** `stress_physics` built twice in
    Release with the same flags: b7c17e6 (JoltPlugin calling Jolt directly)
    in a worktree, and this tree. Runs alternated so heat hit both alike. The
    pile settles to the same bounds on both (y 0.48 to 19.25).
    - **The first cut was slower:** 1.63 ms/step before, 1.82 after (medians
      of 5), +0.19 ms. Not the boundary (2 000 rows of 64 bytes), but two
      pieces of bookkeeping on the new path:
      - **the provider tracked moved bodies nobody asked for.** Each step
        looked every active body up twice and inserted it in a set, though
        the engine reads `READ_ALL` and never drained it. Tracking now starts
        at the first moved-only read, which returns every dynamic body. The
        contract's "may have moved" allows a superset, and now says so.
        Kinematic targets are driven from a set of the bodies that have one,
        not a walk over all 2 000.
      - **the plugin rebuilt an entity-to-row map every step,** 2 000
        allocations. It is now kept across steps and checked on use (the
        row's `userId`), rebuilt at most once a call, and a miss is trusted
        only while no body was spawned or destroyed and the row count is
        unchanged.
    - **After both:** 1.52 ms/step before, 1.46 after (medians of 7). The
      seam costs nothing measurable here; recorded in provider-abi.md §4.2.
  - **Tests added, each break caught:**
    - `physics_conformance_test`: the first moved-only read after untracked
      steps has the falling box and no static or kinematic body. Dropping the
      seed failed it, and leaving a kinematic body out of the driven set
      failed its kinematic check.
    - `physics_authority_test` §6: a dynamic body spawned mid-play falls in
      the ECS, and so does one spawned in the frame another was destroyed.
      Nothing tested this before: an index that never rebuilt passed all 146
      unit tests. It now fails both checks, and trusting a miss on an
      unchanged row count alone fails the second.
  - **The contract is frozen** (`docs/contracts/physics-provider.md`), and
    provider-abi.md's status says both audio and physics are live behind
    seam B.
  - Unit (146), fuzz-regress (11), the determinism gate and `stress_physics`
    pass.
  - **Next:** WO-096, the FPS and AI kits on the C combat kit, which waited
    on this order.
