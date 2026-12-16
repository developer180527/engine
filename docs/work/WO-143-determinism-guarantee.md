---
status: plan
id: WO-143
title: Determinism in levels — replay across processes, any thread count, Mac equals Linux; each level a guarantee with its proof
program: providers
priority: P1
size: L
state: done
done: 2026-12-16
evidence: determinism_gate_test (35 pairs gating), platform_take_test and last_rotor_take_test on the macOS arm64, Linux x86-64 (GCC, Clang) and Linux arm64 CI legs, run 49733252076 (7e9710e4)
owner: claude
depends: []
touches: [src/runtime/runtime.h, src/runtime/runtime_sim.cpp, src/runtime/take.h, src/runtime/take.cpp, src/runtime/sim_hash.h, src/runtime/sim_classification.cpp, src/runtime/sim_command.cpp, src/runtime/scripting/script_host.h, src/plugins/lua_script_plugin.h, src/capi/eng_lua.cpp, src/capi/eng_play.cpp, src/capi/eng_world.cpp, src/components/sim_random.h, src/components/timers.h, src/physics/jolt_jobs_adapter.h, third_party/lua/src/, tests/determinism_gate_test.cpp, scripts/engine_audit.py]   # 2026-12-16: not include/eng nor jolt_provider.cpp while WO-124 holds them; engRandom and the cross-platform mode need them, agreed with its owner then
source: research 2026-12-08 (Box2D 3.1's three levels and its float rules; Jolt's cross-platform mode and its push_heap tie bug; Rapier's enhanced-determinism; Factorio FFF #415, a thread-order desync hidden since 2017; Frontier at GDC 2024, "protect the programmer"; Riot's record-and-replay); DR-0044
---
## Why
Determinism cannot be added once games depend on iteration order, clocks or unseeded randomness; it can only be kept. The instrument exists and is ahead of most engines: `simhash::hashWorld` over classified components, `determinism_gate_test` (7 tiers, A vs A' and 1 vs 2 frames per tick, all 14 pairs gating), takes (`take.h`, replay R1, a command digest and world hash per tick), commands that record intent (`sim_command.h`), no clock in the step (DET-01), ids minted in the sim from the world (WO-097), sorted contacts (DR-0038), `-ffp-contract=off` everywhere, correctly rounded `sin` and `pow`. L1 replay, L2 threads, L3 platforms, L4 rollback (its own order once L1-L3 hold): [DR-0047](../process/decisions/DR-0047-determinism-in-four-levels.md).

## Done when
**L1**
- [x] Lua seeded per world (2026-12-16): the state opens at Play with the session's seed, which a take records (version 2), and all its randomness comes from it: string hashes, `math.random`, `math.randomseed()`, `table.sort`'s pivots. Objects hash and print by an id, not an address; the collector's timing no longer depends on one, nor on where the project lies (`third_party/lua/ENGINE_CHANGES.md`). About 1 ns per object made. BUG-0305
- [x] the gate compares run A with the same run in another process (A vs X, 21 pairs gating), and its script tiers run a script: before the fix all 12 script pairs diverged at tick 0, A vs A' in one process included, which had passed because no script ran
- [x] `engRandomFloat`, `engRandomInteger` (C, Lua; 2026-12-16): a stream per name, from the session's seed, hashed. The numbers scripts and kits see for timers, queries, components, streams, blobs and scenes are counted from the seed too (BUG-0306). DET-01 refuses clocks and RNG in all simulation code and our Lua; the files that read one for something else are listed with what for. Left: asset handles are numbered by load order in the process, so a game must not order by them
- [x] every component type is classified or the world refuses to start, naming it (2026-12-16): types, not what entities hold, so one first used mid-run and the world's singletons are covered; timers are hashed now. A type first registered mid-run is not caught until the next start

**L2**
- [x] the gate runs each tier with 1 and 16 job workers against the machine's own count (2026-12-16, 35 pairs gating) and nothing diverged: job results merge in an order that does not depend on which thread finished first. Its physics tier had run no job since 2026-12-06 (BUG-0307); it checks now that the pool got work. With both contact sorts taken out it diverges at tick 0
- [x] every sort in simulation code orders totally, and no walk of an unordered container reaches the simulation (2026-12-16: all read, none was wrong). The audit's DET-02 refuses an unstable sort or heap, and a walk of an unordered or pointer-keyed container, without a `// total:` or `// order-free:` reason beside it. It reads text, so a walk through an iterator kept elsewhere or an algorithm gets past it. The reasons for `jolt_provider.cpp` and `input_manager.cpp` stand in the audit until WO-124 lets go of them

**L3**
- [x] Jolt's `JPH_CROSS_PLATFORM_DETERMINISTIC`, always on rather than when a project asks (DR-0047). Cost, Release on an M4 Pro (2026-12-16): the Last Rotor's bot, 6000 frames, 78.5 ms of CPU without and 78.4 with; 120 bodies awake, 593 ms and 605 (+2 %)
- [x] a committed take replays to the same hashes on the macOS and Linux CI legs (`platform_take_test`, `tests/fixtures/platform.take`, 2026-12-16: arm64 unoptimized, arm64 Release and x86-64 Release under Rosetta agree at all 300 ticks; without the mode, or before BUG-0308, they part at tick 1). The macOS leg and all three Linux legs pass it (runs 49730441212, 49733252076). The farm's long runs are WO-084's

**Kept honest**
- [x] the decision record states the four levels, what each excludes (Lua state, Jolt internals and kit members are outside the hash until L4) and which test holds each: DR-0047
- [x] a take attached to a bug report becomes a test that replays it (2026-12-16): `ENGINE_RECORD_TAKE=<file>` makes the editor save each Play at Stop, and every file in `samples/last_rotor/takes/` is replayed by `last_rotor_take_test`, whose head says how to fix a bug with one. The first is a bot's 20 s at the mouse and keyboard, made the same to the byte on arm64 and x86-64 (Rosetta); a zombie 0.0001 m/s faster fails it at step 2. Found by it: BUG-0310. A run started again from a menu is not an intent, so a take is good up to there

## Not in scope
L4 rollback (needs Jolt `SaveState`, a Lua snapshot or a rule that Lua holds no simulation state, and kit save/load hooks). Networking (`networking-is-a-provider`).
