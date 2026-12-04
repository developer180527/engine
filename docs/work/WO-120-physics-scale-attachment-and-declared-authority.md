---
status: plan
id: WO-120
title: Physics follows scale, bodies can be attached, and who moves an entity is declared, not guessed
program: providers
priority: P3
size: L
state: todo
depends: []
touches:
  - src/physics/physics_plugin.h
  - src/physics/jolt_provider.cpp
  - src/runtime/transform_authority.h
  - tests/transform_authority_test.cpp
  - tests/physics_conformance_test.cpp
source: external review, 2026-12-04 (3.1–3.4); open-questions.md, Physics and movement
---
## Why
Four limits that a game hits as soon as it builds anything mechanical. They were open questions until a review raised them together. Scaling an entity does not scale its collider. A body cannot be attached to anything: bodies in hierarchies are refused, and constraints do not exist. Who may move an entity is worked out at run time from `RigidBody::bodyType` and `CharacterController`, which is shaped like Jolt, and a designer learns that a write was dropped only when the debug watcher fires.

## Done when
- [ ] **Scale reaches the collider.** A change of `Transform.scale` rebuilds the body's shape. The cost is measured first, and the rule is written down (uniform only, or not).
- [ ] **Constraints:** fixed, hinge, slider and distance, through the physics provider's C table (a contract change), with a conformance case for each.
- [ ] **Authority is declared** on the component (static, kinematic, simulated, character, script) and shown in the inspector. A write that will be dropped is refused when the scene loads or the edit is made, not found by a watcher. The rule no longer reads Jolt's types, so a second physics provider fits it.

## Log
