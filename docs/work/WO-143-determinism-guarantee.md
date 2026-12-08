---
status: plan
id: WO-143
title: Same binary, same platform, same inputs, same world — determinism as a guarantee, checked by a hash per tick
program: providers
priority: P1
size: L
state: todo
depends: []
touches:
  - src/runtime/
  - src/core/jobs/
  - include/eng/
  - scripts/engine_audit.py
source: research 2026-12-08 (Unreal and Unity cannot offer it and third parties sell it, Photon Quantum; Factorio's cross-platform lockstep and per-tick desync hash; Overwatch's deterministic simulation for prediction); DR-0044
---
## Why
Determinism cannot be added once games depend on iteration order, wall clocks or unseeded randomness; it can only be kept from the start. It buys replays from inputs alone, lockstep and rollback networking, bug reports that replay exactly, and a test farm that compares runs. We already step at a fixed rate and have correctly rounded `sin` and `pow` (DR-0044). The determinism research will refine this order before it starts.

## Done when
- [ ] **The guarantee written** as a decision: tier 1, same binary and platform and inputs give the same world bit for bit; tier 2 (across platforms) opt-in and later
- [ ] **Order:** systems run in a fixed order; job results merge in a fixed order whatever the thread count; no hash-map iteration in simulation code, an audit rule
- [ ] **Randomness:** `engRandom` streams seeded per world and per system; no other source in simulation code (audit); Lua's string-hash seed fixed per world
- [ ] **Time:** no wall clock in simulation code (audit); the sim reads only its tick
- [ ] **Providers:** each declares whether it is deterministic; physics runs in its deterministic mode when the project asks
- [ ] **Hash and replay:** `engWorldHash` over simulated components; inputs recorded per tick; a replay re-runs and names the first tick and component that differ
- [ ] **Proof:** the Last Rotor's scripted run (WO-124) twice, and with 1 and N job threads, gives the same hash every tick; the farm's determinism lane (WO-084) runs it

## Not in scope
Networking (`networking-is-a-provider`). Fixed-point maths.
