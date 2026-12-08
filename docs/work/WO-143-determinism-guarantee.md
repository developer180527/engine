---
status: plan
id: WO-143
title: Determinism in levels — replay across processes, any thread count, Mac equals Linux; each level a guarantee with its proof
program: providers
priority: P1
size: L
state: todo
depends: []
touches:
  - src/runtime/
  - src/plugins/lua_script_plugin.h
  - third_party/lua/src/lstate.c
  - src/physics/
  - include/eng/
  - tests/determinism_gate_test.cpp
  - scripts/engine_audit.py
source: research 2026-12-08 (Box2D 3.1's three levels and its float rules; Jolt's cross-platform mode and its push_heap tie bug; Rapier's enhanced-determinism; Factorio FFF #415, a thread-order desync hidden since 2017; Frontier at GDC 2024, "protect the programmer"; Riot's record-and-replay); DR-0044
---
## Why
Determinism cannot be added once games depend on iteration order, clocks or unseeded randomness; it can only be kept. The instrument exists and is ahead of most engines: `simhash::hashWorld` over classified components, `determinism_gate_test` (7 tiers, A vs A' and 1 vs 2 frames per tick, all 14 pairs gating), takes (`take.h`, replay R1, a command digest and world hash per tick), commands that record intent (`sim_command.h`), no clock in the step (DET-01), ids minted in the sim from the world (WO-097), sorted contacts (DR-0038), `-ffp-contract=off` everywhere, correctly rounded `sin` and `pow`.

What it does not cover, found 2026-12-08:
1. **Lua differs per process.** Its string-hash seed is the time mixed with heap and code addresses (`lstate.c` `luai_makeseed`, not overridden), so `pairs` over string keys changes order run to run; `math.random` is seeded from `time(NULL)` and the sandbox opens it unseeded (`lua_script_plugin.h` `openSafeLibs`). A take replayed in another process diverges on either.
2. **Nothing compares processes.** A vs A' shares the process (the test's header names this); anything keyed by address is invisible.
3. **Nothing compares thread counts.** Box2D tests 1 to N; Factorio's 2017 bug was this.
4. **Sort ties differ by library.** `std::sort` is unstable and libc++ (Mac) and libstdc++ (Linux) order equal keys differently, as Jolt found with `push_heap`; simulation code has 15 `std::sort` and 2 `std::stable_sort`.
5. **Game code has no seeded randomness**, so kits will reach for `rand` or `std::random_device`.
6. **Jolt runs without its cross-platform mode.**

## The levels
Each level is a promise in the decision this order writes, held by a test that fails when it breaks.

| Level | Promise |
|---|---|
| **L1 Replay** | same binary, same machine, any process, any frame rate: the same hash every tick |
| **L2 Threads** | L1 with any job thread count |
| **L3 Platforms** | the same source built for macOS arm64 and Linux x86-64: the same hash every tick, when the project asks for it |
| **L4 Rollback** | snapshot, restore and re-simulate: its own order once L1-L3 hold |

## Done when
**L1**
- [ ] Lua seeded per world: `luai_makeseed` returns the world's seed (recorded in `third_party/lua/ENGINE_CHANGES.md`); `math.random` reseeded from the world's stream at Play; a test shows `pairs` order and `math.random` equal across two processes
- [ ] the gate's A vs A' runs in two processes and compares hash lists; the scripting tier iterates string-keyed tables and draws random numbers, so gap 1 fails it before the fix
- [ ] `engRandom` (C, Lua): streams seeded from the world and a name, recorded in takes; the audit refuses `rand`, `time`, `std::random_device` and clocks in simulation code
- [ ] every component is classified (hashed, or exempt with its reason) or the world refuses to start, naming it

**L2**
- [ ] the gate runs each tier with 1 and N job threads and compares; job results merge in an order that does not depend on which thread finished first
- [ ] every sort in simulation code orders totally (ties broken by stable id) or is the engine's own; the audit refuses a bare `std::sort` there; iteration over unordered or pointer-keyed containers in simulation code refused the same way

**L3**
- [ ] Jolt's `JPH_CROSS_PLATFORM_DETERMINISTIC` when a project asks for L3; its cost measured on the Last Rotor and written here
- [ ] a committed take replays to the same hashes on the macOS and Linux CI legs; the farm's long runs are WO-084's

**Kept honest**
- [ ] the decision record states the four levels, what each excludes (Lua state, Jolt internals and kit members are outside the hash until L4) and which test holds each
- [ ] a take attached to a bug report becomes a test that replays it; the Last Rotor's scripted run (WO-124) is the first

## Not in scope
L4 rollback (needs Jolt `SaveState`, a Lua snapshot or a rule that Lua holds no simulation state, and kit save/load hooks). Networking (`networking-is-a-provider`). Fixed-point maths: Box2D, Jolt and Rapier reach L3 with IEEE floats.
