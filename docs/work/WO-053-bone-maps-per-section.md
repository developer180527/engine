---
status: plan
id: WO-053
title: Skeletons up to 1 024 bones — a bone map per mesh section, splitting what touches more than 128
program: assets
priority: P1
size: L
state: active
depends: [WO-051]
contracts: [cooker, kit-abi]
touches:
  - src/assets/cookers/mesh/mesh_backend.cpp
  - modules/assetlib/include/assetlib/mesh_asset.h
  - src/animation/skin_palette.h
  - src/core/bone_limit.h
  - src/render/pipeline/opaque_pass.cpp
  - shaders/vs_skinned.sc
  - tests/cooked_format
  - src/assets/cookers/mesh/bone_maps.cpp
  - src/render/pipeline/skin_gather.h
  - src/render/pipeline/shadow_pass.cpp
  - src/render/mesh.h
  - src/runtime/services/async_loader/parse.cpp
  - src/runtime/services/asset_service.cpp
  - tests/fuzz_mesh_loader_test.cpp
  - tests/render_pipeline_test.cpp
source: review 2026-10-03 of WO-040 (784efd4)
---
## Why
WO-040 made 128 bones per skinned mesh a hard limit, and production rigs (facial, full body) exceed it, so those characters now fail to cook.

128 is fixed in three places at once: the vertex's 8-bit index into the WHOLE skeleton, the per-entity `mat4[128]` palette slot, and the shaders' `u_boneMatrices[512]`. The skeleton and the draw do not need the same limit. ozz allows 1 024 joints.

## Done when
- [x] the back end finds, per submesh, the skeleton bones its vertices use, writes a bone map of at most 128 entries, and rewrites vertex indices into it (the vertex format stays 8-bit)
- [ ] a submesh that touches more than 128 bones is split: triangles grouped greedily so each group needs at most 128, vertices on a group boundary duplicated
- [x] cooked format v7: each submesh records its bone map (offset, count) into a table of 16-bit skeleton indices. The loader treats it as untrusted (every entry < bone count, every map <= 128); the Rust conformance crate and `fuzz_mesh_loader` learn the fields
- [ ] palettes cover the whole skeleton, sized by joint count from size classes (32/64/128/256/512/1024), not a fixed 128
- [x] each draw gathers its section's bones from the palette into the uniform, main and shadow passes alike; a small mesh uploads only what it uses
- [ ] the cook refuses above 1 024 (ozz's ceiling) by name, not at 128; `MeshCooker::kVersion` bumped; `SkinnedMesh::kMaxBones` changes for kits under WO-051's revision
- [ ] tests: a generated 300-bone rig skinned at rest matches the glTF spec through the contract suite; splitting changes no triangle's skinning; a section touching 129 bones splits into exactly two; the bone map is fuzzed; the palette gather is pinned. Each red with its fix removed
- [ ] measured: frame time and bytes uploaded per frame for 100 animated characters, before and after

## Contract
Changes `cooker`'s output (MeshAsset v7) and `kit-abi` (`SkinnedMesh`'s bone constants).

Nothing: a mesh cooked before v7 is re-cooked (the version bump), as every format change already is.

## Not in scope
- One GPU bone buffer (WO-054).
- Keeping 8 bone influences per vertex instead of 4. Today the extra ones are dropped and reported; add it as an option here only if a real asset needs it.

## Log
- 2026-12-01 — **Part 1 of 3: bone maps, format v7, and the draw's gather.**
  - **Measured first.** The order still matched the tree: 128 is fixed by the
    8-bit joint, the `mat4[128]` palette slot and `u_boneMatrices[512]`
    (`core/bone_limit.h` states it once). Skinned meshes get no LOD levels
    ("static only"), so maps go on level 0's submeshes; the loader still checks
    LOD ranges in case one ever has them.
  - **The format.** `MeshSubmesh`'s four bytes of padding became
    `boneMapOffset`/`boneMapCount` (16 bits each) into a `uint16_t` table at the
    end of the file, so every earlier section keeps its place and LOD ranges
    can carry maps as they are. The 16-bit offset caps one mesh at 65 535 map
    entries (about 512 full sections), refused by name at cook. `loadMesh`
    treats the table as untrusted (see `modules/assetlib/info.md`), and reads
    the fields as 0 before v7.
  - **The cook** (`cookers/mesh/bone_maps.cpp`). The emitter keeps each
    vertex's SKELETON joints at 16 bits beside the vertices, which the
    rest-pose bounds use. Then each submesh's map is the sorted bones its
    vertices weight; a weight-0 joint is no bone and is written 0. A vertex two
    submeshes share is copied when their maps differ, and identical maps share
    one table run. A submesh over 128 bones is refused here; splitting is
    part 2. `MeshCooker::kVersion` 22.
  - **The runtime.** `Mesh::boneMap` and each `SubmeshRange`'s slice, filled by
    the async loader and `AssetService`'s synchronous path (its streaming path
    loads static meshes only). A mesh with maps always lists its ranges, one
    included. Both passes gather `palette[map[i]]` per range
    (`pipeline/skin_gather.h`), skipping a range whose map is already in the
    uniform; the shadow pass draws a mapped caster whole only when every range
    shares one map. R4's counters: `skinnedMappedItems`, `boneMapGathers`,
    `bonesUploaded`.
  - **Found: the shadow pass hung at the draw ceiling** (BUG-0092). Its
    `continue` at the ceiling never advanced the caster. Fixed and pinned.
  - **Found: the loader fuzzer could not reach the maps.** Its submesh ranges
    were two independent draws, so most files with submeshes were refused at
    the range check, before anything behind it ran. Generator 3 makes 80% of
    them valid; the map corruptions then reach the map checks.
  - **Tests, each red with its fix removed:**
    - `mesh_backend_test` 6b: maps sorted, weight-0 excluded, shared vertices
      copied (red: 2 corners read the wrong bones), identical maps shared.
    - `real_gltf_test`: all 14 016 CesiumMan corners, skinned at rest through
      their maps and the cooked bones, land on the file's vertices.
    - `skin_gather_test` (new): map order, pass-through, identity past the
      palette, cut at 128.
    - `render_pipeline_test`: 3 gathers for maps A, A, B, A in both passes, 1
      for a shared map; and the ceiling with shadows (red: hangs, exit 124).
    - `fuzz_mesh_loader`: entries past the skeleton, maps past the table or over
      128, a missing map on a big skeleton, pre-v7 padding; each check removed
      fails it.
    - `tests/cooked_format`: `read_mesh` walks a whole file, and a two-bone
      glTF cooked by the worker has a map per submesh (red: maps left unset).
  - **Left:** splitting, palettes past 128 in size classes, the 1 024 limit and
    `SkinnedMesh`'s revision (part 2); the 300-bone rig and the measurement
    (part 3).
