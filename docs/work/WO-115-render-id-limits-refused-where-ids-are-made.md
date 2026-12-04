---
status: plan
id: WO-115
title: The draw key's id limits are refused where ids are made, not truncated in release builds
program: renderer
priority: P2
size: S
state: todo
depends: []
touches:
  - src/render/world/sort_key.h
  - src/render/material_registry.h
  - src/render/asset_registry.h
source: external review, 2026-12-04 (2.1); open-questions.md, Rendering
---
## Why
A draw's sort key holds a material id in 16 bits and a mesh id in 21 (`sort_key.h`). Debug builds assert. A release build masks: with more than 65,535 live materials two materials alias, `sameBatch` judges them one batch, and they are drawn instanced with one material bound, the wrong one, with nothing in the log. `sort_key.h` itself says the refusal belongs where the id is made.

## Done when
- [ ] The material and mesh registries refuse to make an id past the key's width. The refusal is logged by name, and the caller gets the same answer as for any failed load (a missing material, a missing mesh), never a wrapped id.
- [ ] A test fills the material registry past 65,535 in a release-configured build of the test and checks the refusal. It fails first.

## Not in scope
Sort-depth precision (`depthOf`, `maxDist`): harmless until transparency is sorted by depth; it stays an open question.

## Log
