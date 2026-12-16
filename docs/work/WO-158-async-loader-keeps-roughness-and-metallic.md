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
  - docs/process/bugs/FIXED.md
  - tests/async_loader_test.cpp
  - tests/gltf_writer.h
source: the engine audit of 2026-12-15 (BUG-0013 open since 2026-08-23 with no order)
---
## Why
A cooked material reaches the GPU by three paths, and they disagree. `AssetService`'s drain (`asset_service.cpp`, `Material::standard(mg.baseColorFactor, mg.roughness, ...)`) and `cooked_upload.cpp` apply the cooked roughness and metallic. The AsyncLoader parses them too (`async_loader/parse.cpp` copies both into `MaterialGPUData`), but its upload (`async_loader/upload.cpp`) builds the material with `kStdDefaultRoughness` and `kStdDefaultMetallic`. So the same mesh is shiny or matte depending on who loaded it, and the AsyncLoader is what the editor's spawn and scene loading use (`src/assets/info.md`). BUG-0013 was recorded during a behaviour-preserving migration, which could not change shading; nothing has carried it since.

## Done when
- [x] the AsyncLoader's upload uses `mg.roughness` and `mg.metallic`, as the other two paths do
- [x] a test loads one cooked mesh with a non-default roughness and metallic through each path (AsyncLoader, `AssetService`, `cooked_upload`) and reads the same `Material` values from all three; with the fix reverted it fails on the AsyncLoader's
- [ ] the before/after BUG-0013 asked for, on real content: a cooked sample mesh with authored roughness drawn before and after, the change said in the log; any golden image it moves (`tests/golden/render`) re-recorded with the reason
- [x] BUG-0013 moved to `FIXED.md` with the test as its proof

## Contract
Nothing: cooked materials already carry the values (`assetlib` material records); this makes one path read them as the others do.

## Log
- 2026-12-16 Started. `async_loader/upload.cpp` builds the material from `mg.roughness` and `mg.metallic`. `async_loader_test` §5 cooks one glTF at roughness 0.25, metallic 0.8 (the defaults are 0.7, 0) and loads it by AssetService's sync load (`cooked::buildMesh`), its async drain, and the AsyncLoader: all three read 0.25 / 0.8. With the fix reverted it fails on the AsyncLoader alone (0.700, 0.000). The test fixture writer (`tests/gltf_writer.h`) wrote 0.7 and 0 for every material, the defaults, which is why no test could see this; it now writes the material's own values (the defaults unchanged, so no other fixture moves). BUG-0013 is in `FIXED.md`.
- 2026-12-16 What it changes on real content, by the numbers: only meshes loaded through the AsyncLoader (the editor's spawn, scene loading) whose cooked values differ from 0.7 / 0. In this repo that is `assets/Duck.gltf`: no roughness factor, so glTF's default 1.0 (BUG-0012 pins that the cook keeps it), metallic 0 — it drew at 0.7 and now at 1.0, a broader, dimmer highlight, as AssetService already drew it. A glTF with neither factor cooks 1.0 / 1.0 and now draws fully metallic through this path too. No golden image goes through the AsyncLoader (`tests/golden/render` unchanged). The drawn before/after picture is not made yet: the third item stays open.
