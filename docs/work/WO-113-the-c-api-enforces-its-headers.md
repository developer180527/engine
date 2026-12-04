---
status: plan
id: WO-113
title: The C API enforces what its headers promise — engine-written components are read-only, an unknown run_after is said
program: process
priority: P1
rank: 2
size: S
state: todo
depends: []
touches:
  - src/capi/eng_world.cpp
  - include/eng/eng_components.h
  - include/eng/eng_world.h
  - tests/eng_api_misuse_test.cpp
source: two external reviews, 2026-12-04 (finding A3, limitation "unknown run_after names"), checked against the source and reproduced
---
## Why
`eng_components.h` says of `core.CharacterState` and `core.CollisionEvents`: "Read it, do not write it." Nothing enforces that. Reproduced on 2026-12-04: a WRITE query, `engAddComponent` and `engSetComponent` on both are all accepted. The harm is bounded. Physics rewrites both every step, and `engGetContacts` already checks `CollisionEvents` against its own stream (`eng_play.cpp`), so a bad write gives fewer records, never a bad pointer. But a kit that writes `grounded` misleads every other kit until the next step, and a header that is not enforced will be broken by someone.

## Done when
- [ ] **Engine-written components are read-only through the C API.** Each component entry carries who may write it. For the two physics components, `engCreateQuery` refuses `ENG_ACCESS_WRITE` and `ENG_ACCESS_WRITE_MARKED`, and `engAddComponent`, `engSetComponent` and `engRemoveComponent` refuse too, each naming the component and saying physics writes it. Physics itself writes through the engine's C++, so it is not affected. The header's sentence names the error code. Test: each refusal, failing first.
- [ ] **A `run_after` name that no system has is said once.** Late binding stays: `eng_world.h` deliberately allows naming a system made later. When a phase first runs and a name is still unknown, it is logged once, as a warning naming the system and the name, so a typo is seen. Test: the warning appears once, and not at all once a system with that name exists.

## Log
