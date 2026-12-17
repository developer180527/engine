---
status: decided
id: DR-0047
title: Determinism is promised in levels, each held by a test; every build simulates the same on every CPU
date: 2026-12-16
source:
  - archive:docs/work/WO-143-determinism-guarantee.md
---

## Decided
The world is what the classified components hold (`simhash::hashWorld`). The same start, seed and intents give it
bit for bit, at every fixed step:

| Level | Whatever the | Held by |
|---|---|---|
| L1 Replay | process, frame rate | `determinism_gate_test` (A/A', A/B, A/X), `sim_replay_test` |
| L2 Threads | number of job workers | `determinism_gate_test` (A/1, A/16), audit DET-01 and DET-02 |
| L3 Platforms | CPU, compiler, optimization: the same source on macOS arm64 and Linux x86-64 | `platform_take_test`, `last_rotor_take_test`: committed takes, replayed by every CI leg |
| L4 Rollback | not promised: restore a tick and run on | nothing yet |

L3 is always on, not asked for by a project: Jolt is built cross-platform deterministic, `-ffp-contract=off` covers
the rest, and maths is CORE-MATH's (DR-0044).

**Outside it.** Lua's state, Jolt's own and kit members are seen only once they reach a component, until L4. A script
stopped by its time limit is stopped by the wall clock. Asset handles are numbered by load order. A kit that reads the
device, a clock or its own random numbers is on its own; on macOS one gets CORE-MATH only by linking `engine_crmath`, as the Last Rotor's does (BUG-0310). Windows is compared and told, not promised. Another version
of the source is another simulation: its change records the take again.

## Rejected
- **L3 when a project asks**: Jolt's switch is compiled into its types, so it means two engine builds to test and ship.
  It costs the Last Rotor nothing that can be measured, and 2 to 3 % of the CPU with 120 bodies awake.
- **Fixed-point maths**: IEEE floats are enough; Box2D, Jolt and Rapier do the same.

## Why
Replays, bug reports and lockstep networking need it, and it cannot be added once games depend on its absence.

## What would reverse it
A shipped game whose profile shows the fused multiply-adds are worth more to it than replays across machines.
