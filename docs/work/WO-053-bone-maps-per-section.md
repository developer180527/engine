---
status: plan
id: WO-053
title: Skeletons up to 1 024 bones — a bone map per mesh section, splitting what touches more than 128
program: assets
priority: P1
size: L
state: done
done: 2026-12-01
evidence: skinned_rig_test (a 300-bone glTF through the cgltf front end, the contract comparison, the cooker and the gather, against the spec), mesh_backend_test 6b-6d, skin_palette_test, animator_system_test, skinned_bench (100 characters, before and after); every check red with its fix removed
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
  - src/systems/animator_system.h
  - src/components/skinned_mesh.h
  - src/render/renderer/extract.cpp
  - src/runtime/module_loader.h
  - src/scene/entity_serializer.h
  - tests/mesh_backend_test.cpp
  - tests/animator_system_test.cpp
  - tests/skin_palette_test.cpp
  - tests/module_abi/tests/gate.rs
  - tests/skinned_rig_test.cpp
  - tests/skinned_bench.cpp
  - tests/import_contract.h
  - src/render/submit_stats.h
source: review 2026-10-03 of WO-040 (784efd4)
---
## Why
WO-040 made 128 bones per skinned mesh a hard limit, and production rigs (facial, full body) exceed it, so those characters now fail to cook.

128 is fixed in three places at once: the vertex's 8-bit index into the WHOLE skeleton, the per-entity `mat4[128]` palette slot, and the shaders' `u_boneMatrices[512]`. The skeleton and the draw do not need the same limit. ozz allows 1 024 joints.

## Done when
- [x] the back end finds, per submesh, the skeleton bones its vertices use, writes a bone map of at most 128 entries, and rewrites vertex indices into it (the vertex format stays 8-bit)
- [x] a submesh that touches more than 128 bones is split: triangles grouped greedily so each group needs at most 128, vertices on a group boundary duplicated
- [x] cooked format v7: each submesh records its bone map (offset, count) into a table of 16-bit skeleton indices. The loader treats it as untrusted (every entry < bone count, every map <= 128); the Rust conformance crate and `fuzz_mesh_loader` learn the fields
- [x] palettes cover the whole skeleton, sized by joint count from size classes (32/64/128/256/512/1024), not a fixed 128
- [x] each draw gathers its section's bones from the palette into the uniform, main and shadow passes alike; a small mesh uploads only what it uses
- [x] the cook refuses above 1 024 (ozz's ceiling) by name, not at 128; `MeshCooker::kVersion` bumped; `SkinnedMesh::kMaxBones` changes for kits under WO-051's revision
- [x] tests: a generated 300-bone rig skinned at rest matches the glTF spec through the contract suite; splitting changes no triangle's skinning; a section touching 129 bones splits into exactly two; the bone map is fuzzed; the palette gather is pinned. Each red with its fix removed
- [x] measured: frame time and bytes uploaded per frame for 100 animated characters, before and after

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
- 2026-12-01 — **Part 2 of 3: splitting, palettes by size class, 1 024 bones.**
  - **Two limits, not one.** `core/bone_limit.h` now states
    `kMaxSkeletonBones` (1 024: ozz's `Skeleton::kMaxJoints` in the vendored
    copy, checked, not assumed) and `kMaxDrawBones` (128: the shaders' uniform
    and `assetlib::kBoneMapMax`, asserted equal in `bone_maps.cpp`).
    `kMaxBones` is gone, so every use had to choose one; the shaders and
    `u_boneMatrices` are unchanged at 128.
  - **Splitting** (`bone_maps.cpp`, step 0). A submesh's triangles, in index
    order, are grouped greedily: a group takes the next triangle unless its
    bones would pass 128. Groups are runs of the original indices, so nothing
    is reordered and materials (`materialIndex`, not submesh position) are
    kept; the seam's vertices are copied by the existing shared-vertex rule.
    The cook notes how many submeshes it added. `MeshCooker::kVersion` 23.
  - **Palettes by size class** (`animation/skin_palette.h`): 32, 64, 128,
    256, 512, 1 024 bones, each its own chunked, lock-free pool, the class in
    a slot's top four bits (`bonesAt(slot)` reads it without a lock). Every
    chunk stays 512 KB, so an empty game still allocates nothing and a
    20-bone prop's palette is 2 KB, not 8. The animator takes the class that
    fits and swaps up when an entity's skeleton outgrows it; its bind-pose
    buffer moved off the worker's stack (64 KB at 1 024). Extraction never
    reports more bones than the palette holds.
  - **Kit ABI.** `SkinnedMesh` revision 1: `kMaxBones` 1 024, `paletteSlot`
    carries a class, `kMatrixSize` removed (written up in
    `docs/guides/kit-abi-revisions.md`, header recorded). The SCENE revision
    stays 0: nothing saved changed, and the frozen scene fixtures confirmed
    that bumping it would have stamped a marker into every scene with a
    skinned entity for nothing.
  - **Found: the kit refusal lost its guide** (BUG-0093). With two components
    past revision 0 the one-line message ran past the logger's 192 bytes and
    cut off the guide's path. One line per component now, then the guide.
  - **Tests, each red with its fix removed:**
    - `mesh_backend_test` 6c: 129 bones split into exactly two, same material,
      consecutive runs, seam copied, the cook says so; 1 024 into 9; 128
      stays whole; every corner's position, bones and weights unchanged
      through its map (red: "internal: a split submesh still weights 129").
      Section 1: a 300-bone skeleton cooks, 1 024 cooks, 1 025 is refused by
      name (red with the limit at 128).
    - `skin_palette_test`: every class across three chunks, the class each
      size gets, nothing past 1 024, classes as separate storage, a released
      slot back to its own class (red: every acquisition in one class).
    - `animator_system_test`: 1 025 bones never gets a palette; 129, 300 and
      1 024 are written on both routes, last bone included (red: guard at
      128); a 20-bone entity switched to 300 bones gets a 512-bone palette
      and returns its old one (red: no swap).
    - `module_abi` gate: both components and the whole guide path (red: the
      one-line message).
  - **Found, not in this order: `brief` had slowed to 1.7 s** (BUG-0094), one
    git process per `touches:` path, so `work_orders_test`'s 2 s budget failed
    under parallel ctest (the intermittent failure part 1 reported). One
    batched call now: 0.19 s, and WO-067's ignored-path rule has its first
    test.
  - **Not pinned:** extraction's clamp to the palette. It sits behind
    `Renderer::buildView`, which needs a device; it is a guard for a skeleton
    handle swapped between animation and render, not a fix for something
    seen.
  - **Left (part 3):** the generated 300-bone rig through the contract suite
    and the measurement (frame time and upload bytes, 100 characters).
- 2026-12-01 — **Part 3 of 3: the 300-bone rig, the measurement, and what it found.**
  - **The rig** (`impcontract::build::wideRig`). Every bone weighted (vertex i
    to bones i and i+1), so its one submesh weights all 300 and must split;
    every bone bound 1 cm from the last, so each bone's skin matrix at rest is
    a different translation and a joint on the wrong bone moves its vertex.
    (`rig()` binds at rest, where every skin matrix is the identity and a
    wrong bone cannot be seen.)
  - **`skinned_rig_test`** (new): the rig written as a .gltf, read by the cgltf
    front end and passed by the contract suite's comparison; cooked by the
    real `MeshCooker` (v7, 301 bones with the glTF root, split into 3 draws of
    at most 128 covering every bone); every one of the 894 cooked corners
    skinned at rest through its map, and again through `skin::gatherBones`
    from a 301-bone palette, lands where the glTF spec skins its vertex. Red:
    no seam copies (6 corners off by up to 1.25 m), a gather ignoring the map
    (894 off), no split (the cook refuses).
  - **Measured** (`tests/skinned_bench.cpp`, Release, 100 characters, a
    shadow-casting sun, Noop backend so render is recording only; median of
    41 frames; anim is `AnimatorSystem::tick` on 12 workers). "Before" is the
    map-less path, which is byte for byte what the passes did before WO-053:

    | character | path | anim ms | render ms | uploads | bone bytes / frame |
    |---|---|---|---|---|---|
    | prop, 20 bones, 1 section | before / after | 0.03 | 0.025 | 200 | 250 KB |
    | humanoid, 65 bones, 1 section | before / after | 0.05 | 0.038 | 200 | 812 KB |
    | humanoid, 65 bones, 4 overlapping sections | before | 0.05 | 0.061 | 200 | 812 KB |
    | | maps (parts 1-2) | 0.05 | 0.088 | 800 | 1 325 KB |
    | | after | 0.05 | 0.060 | 200 | 812 KB |
    | sword, 65-bone skeleton, uses 12 | before | 0.04 | 0.037 | 200 | 812 KB |
    | | after | 0.04 | 0.024 | 200 | 150 KB |
    | rig, 128 bones, 1 section | before / after | 0.07 | 0.054 | 200 | 1 600 KB |
    | rig, 300 bones, 3 sections | after (refused before) | 0.13 | 0.18 | 600 | 3 825 KB |
    | rig, 1 024 bones, 9 sections | after (refused before) | 0.33 | 0.70 | 1 800 | 13 100 KB |

    GPU time is not measured (no device); the bytes are what the GPU receives.
    The 1 024-bone row is why one GPU bone buffer (WO-054) is next: 13 MB of
    uniform updates a frame for 100 characters.
  - **Found: bone maps sent more than the palette** (BUG-0095). Parts 1 and 2
    mapped every skinned mesh, and the bench showed overlapping sections on a
    small skeleton sending 63% more, and even a whole-palette map recording
    slower (the gather's copy). The cook now writes maps on a skeleton of at
    most 128 only when they send strictly fewer matrices; otherwise the joints
    index the skeleton, which v7 and the renderer already allowed. Pinned by
    `mesh_backend_test` 6d; the column, the hat and the 128 strip now cook
    without maps, and the conformance crate's fixture gained an unweighted
    third bone so its two one-bone maps are the cheaper choice.
    `MeshCooker::kVersion` 24, so meshes cooked at 23 are re-cooked.
  - **Also:** `SubmitStats::shadowBonesUploaded`, so the shadow pass's bytes
    are counted like the colour pass's (pinned in `render_pipeline_test`), and
    the diag report prints both in KB.
