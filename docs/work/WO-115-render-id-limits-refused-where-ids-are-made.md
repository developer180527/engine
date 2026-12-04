---
status: plan
id: WO-115
title: The draw key's id limits are refused where ids are made, not truncated in release builds
program: renderer
priority: P2
size: S
state: done
done: 2026-12-04
evidence: tests/render_registry_test.cpp::testKeyLimit, built with NDEBUG (3 failures before the fix: the 65,536th material got id 65,536, which the key reads as 0); BUG-0185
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
- [x] The material and mesh registries refuse to make an id past the key's width. The refusal is logged by name, and the caller gets the same answer as for any failed load (a missing material, a missing mesh), never a wrapped id.
- [x] A test fills the material registry past 65,535 in a release-configured build of the test and checks the refusal. It fails first.

## Not in scope
Sort-depth precision (`depthOf`, `maxDist`): harmless until transparency is sorted by depth; it stays an open question.

## Log
- 2026-12-04: done. `MaterialRegistry` and `AssetRegistry` take their highest id from `sort_key.h` (16 and 21 bits) and refuse past it: logged naming the material or mesh, an invalid handle returned, the caller's mesh not taken so it frees its own buffers, and the revision unchanged. Callers that cached a handle now treat it as a failed load: the named-material cache is not written, and a refused mesh, sync or async, unloads the materials it made. The test target is built with NDEBUG. Meshes are checked at a cap of 2, because 2,097,151 real ones is too slow for a unit test. Unit lane and ASan/UBSan: clean.
