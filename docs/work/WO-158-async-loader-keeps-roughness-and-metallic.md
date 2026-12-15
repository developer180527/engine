---
status: plan
id: WO-158
title: One cooked material, one look — the AsyncLoader's upload keeps roughness and metallic (BUG-0013)
program: assets
priority: P2
size: S
state: todo
transition: false
depends: []
touches:
  - src/runtime/services/async_loader/upload.cpp
  - docs/process/bugs/BUG-0013-the-source-import-upload-path-drops-cooked-roughness.md
source: the engine audit of 2026-12-15 (BUG-0013 open since 2026-08-23 with no order)
---
## Why
A cooked material reaches the GPU by three paths, and they disagree. `AssetService`'s drain (`asset_service.cpp`, `Material::standard(mg.baseColorFactor, mg.roughness, ...)`) and `cooked_upload.cpp` apply the cooked roughness and metallic. The AsyncLoader parses them too (`async_loader/parse.cpp` copies both into `MaterialGPUData`), but its upload (`async_loader/upload.cpp`) builds the material with `kStdDefaultRoughness` and `kStdDefaultMetallic`. So the same mesh is shiny or matte depending on who loaded it, and the AsyncLoader is what the editor's spawn and scene loading use (`src/assets/info.md`). BUG-0013 was recorded during a behaviour-preserving migration, which could not change shading; nothing has carried it since.

## Done when
- [ ] the AsyncLoader's upload uses `mg.roughness` and `mg.metallic`, as the other two paths do
- [ ] a test loads one cooked mesh with a non-default roughness and metallic through each path (AsyncLoader, `AssetService`, `cooked_upload`) and reads the same `Material` values from all three; with the fix reverted it fails on the AsyncLoader's
- [ ] the before/after BUG-0013 asked for, on real content: a cooked sample mesh with authored roughness drawn before and after, the change said in the log; any golden image it moves (`tests/golden/render`) re-recorded with the reason
- [ ] BUG-0013 moved to `FIXED.md` with the test as its proof

## Contract
Nothing: cooked materials already carry the values (`assetlib` material records); this makes one path read them as the others do.

## Log
