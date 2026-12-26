---
status: as-built
tier: hardened
verified: 2026-12-26
parses-external-input: true
covers:
  - src/assets/
tests:
  - tests/cooker_test.cpp
  - tests/import_frontend_contract_test.cpp  # the import-frontend contract and its suite
  - tests/mesh_backend_test.cpp              # the one cook back end, ImportedScene -> cooked mesh
  - tests/frontend_cgltf_test.cpp            # glTF front end: the contract suite on real .gltf files
  - tests/frontend_assimp_test.cpp           # Assimp front end: the contract suite on real COLLADA files
  - tests/cooked_texture_resolution_test.cpp # a cooked mesh finds its external texture (BUG-0063/0064)
  - tests/cook_infra_test.cpp
  - tests/asset_cook_request_test.cpp  # a missing cook is a job: placeholder, cook, swap (WO-018)
  - tests/decimate_test.cpp           # a level must be genuinely cheaper
  - tests/residency_test.cpp
  - tests/fuzz_mesh_loader_test.cpp   # cooked-binary parse the loaders depend on
  - tests/cook_hardening_test.cpp     # worker IPC framing + DDC GC
  - tests/cook_deps_test.cpp          # declared inputs must move the cook key
---
# Assets

## Purpose
The asset pipeline, end to end: stable identity, source-format import,
cooking to engine-native binaries, and loading those binaries back. Folder
structure mirrors the stages — and the library layering:

```
assets/
├── asset_ref.h            identity (engine_core-safe headers)
├── cook_requests.h        a missing cook is a JOB (WO-018)  [header only]
├── import/                source formats → ImportedScene  [engine_cooking]
├── importers/             stb/cgltf implementation TUs     [engine_cooking]
├── cookers/               source → .cache binaries        [engine_cooking]
└── loaders/               cooked binaries → GPU           [engine_runtime]
```
The runtime parses NO source format (WO-018): the glTF and Assimp runtime
importers, `ImporterRegistry` and `MeshImporter` are deleted, and
`importers/` keeps only the single-header decoders, which only the cook
stack uses. `anim_from_scene.cpp` and `clip_source.cpp` are engine_cooking.

## Prefabs (`prefab.h`, WO-126)
The prefab file format and its expand and collapse between a scene's saved
instances and their entities, as JSON with no flecs. The cook expands, so the
game loads plain entities and never reads a prefab file. A cooked scene is
stale when a prefab it places is newer (`sceneDependsOnNewerAssets`). The
contract is `docs/contracts/prefab-format.md`.

## Identity — AssetRef (`asset_ref.h`)
THE way scenes reference assets on disk:
`{"asset": "<uuid>", "path": "assets/models/mask.glb"}`.
UUID (assetlib) is the identity — survives sessions, machines, renames and
moves (the registry re-matches moved files by content hash at scan time).
The path is project-relative, never absolute. Resolution: uuid → registry →
current path; then relative path; legacy absolute paths tolerated read-only.
Session handles (registry slot indices) must NEVER be serialized.
`tools/scene_resave.cpp` migrates legacy scenes.

## Import format (`import/`, WO-010)
`ImportedScene` is the engine's own import format: what a source file *means*,
in engine conventions (right-handed, +Y up, metres, top-left UVs, CCW front
faces), owned by value. Two front ends produce it (`frontend_cgltf`,
`frontend_assimp`), checked by `imported_scene_check.h`; `fake_frontend.h` is
the contract's fake.

**The one cook back end is built** (`cookers/mesh/mesh_backend.cpp`, WO-011):
`meshcook::cookImportedScene` turns an `ImportedScene` into a cooked mesh plus
sibling `.ctex` textures. It bakes static meshes (flipping the winding of a
mirrored instance), keeps skinned ones in bind space, generates missing
tangents, cooks every texture to a deduplicated sibling, and builds the ozz
skeleton and clips. A sibling already there with its bytes (perhaps the cache's
read-only hardlink) is used; it is never written in place (BUG-0200). It refuses an invalid scene, a `Wrong` loss, or a rig over
`kMaxSkeletonBones` (1 024, `core/bone_limit.h`). A skinned cook gives each submesh a
bone map (`cookers/mesh/bone_maps.cpp`, WO-053): the bones its vertices weight,
its vertices' joints rewritten to index it, and a vertex two submeshes share
copied when their maps differ. On a skeleton of at most 128 bones it writes
maps only when they upload fewer matrices than the whole palette (the sections'
maps summed, a repeat of the one before free); otherwise the joints index the
skeleton, as before maps. Always-maps sent a 65-bone humanoid in four
overlapping sections 63% more bone bytes (BUG-0095, `tests/skinned_bench.cpp`). A submesh weighting more than 128 bones
(`kMaxDrawBones`) is split first, its triangles grouped greedily in index
order, each group a submesh of the same material. It is additive: `MeshCooker::cook` still dispatches to the
per-parser paths until WO-012/013 switch each format. Where the old paths
disagreed, and what it chose: `docs/plans/imported-scene.md` §7.1. The helpers
all paths share (LODs, sibling textures, the normal-matrix guard) live in
`cookers/mesh/cook_common.*`.

- **Depends on nothing but the standard library** (audit LAYER-05), so no
  parser's types can reach the back end. Front ends are `frontend_<library>.*`
  and are the only files here allowed to include their library.
- **Every loss is reported**: `ImportedScene::dropped`, with an effect of
  `Wrong` (the back end refuses) or `Less` (it cooks and logs).
- **The contract suite** (`tests/import_contract.h`) is what every front end
  must pass. It compares by meaning, not bytes, so vertex reordering, welding
  and node flattening are free, but winding, units, axes, weights and losses
  are not. Design: `docs/plans/imported-scene.md`. Contract:
  `docs/contracts/import-frontend.md`.

## A missing cooked asset is a job (`cook_requests.h`, WO-018)
The runtime loads cooked content only. Asked for an asset by its SOURCE path
(`AsyncLoader`, which the editor's spawn and scene loading use) with no Ready
cook, it asks an `ICookRequests`:
- **real**: the editor's `CookService` puts the asset in scope, cooks it
  first, and the loader swaps it in when the registry says Ready;
- **null**: no cooker in this build (player, server, `engine_host`,
  `scene_resave`), so it is Failed at once, "not cooked: <path>";
- **fake**: `tests/asset_cook_request_test.cpp`.

While Pending (and after a failure) a scene entity shows the primitive cube,
recorded in `MeshPlaceholder`, so a save still writes the authored
reference. A cooked mesh whose materials name uncooked textures waits for
those cooks too, so it never appears untextured and then changes.
Contract: `docs/contracts/cook-request.md`.

Until WO-018 there were three paths instead: the runtime glTF importer
(static geometry only), the AsyncLoader's Assimp parse, and the cooked
load, plus a search of the model's folder for textures named like it. The
same model looked different depending on whether it had been cooked yet.

## ENGINE_COOK_DETERMINISM_CHECK — cook twice, compare, fail

The DDC names a cooked output by a hash of its **inputs**, so a cooker that is not
a pure function of those inputs makes the cache serve bytes that recooking would
not reproduce — and the disagreement travels to everyone who pulls from the shared
store. We shipped exactly that and found it by READING code: the decimator's
`(int32_t)std::floor(NaN)` is `INT_MIN` on x86-64 and `0` on arm64, so two
machines cooked different LOD levels from one mesh.

`ENGINE_COOK_DETERMINISM_CHECK=1` cooks every asset twice and compares. It lives
in `dispatchCook`, the one choke point both the serial and batch pipelines share,
so neither can bypass it. It compares:

- the **primary output's** bytes (`blake3File` — the same hash the DDC keys on);
- every **extra output** by BASENAME, because the second cook writes into a
  directory of its own so absolute paths cannot match. A cooker deterministic in
  its primary and not in its sibling `.ctex` blobs is still broken;
- the **recorded dependencies**, which feed the next cook's key, so a cooker that
  varies here makes staleness itself non-deterministic;
- and whether the second cook **failed at all** — one-shot state looks fine in a
  clean build and breaks the moment anything cooks twice.

A mismatch **fails the cook.** A warning would be read as advisory, and the damage
is not local.

An ENVIRONMENT VARIABLE rather than a build flag, copied from vCAD's
`CAD_PLUGIN_DETERMINISM_CHECK`: it can be turned on against a build that already
exists, on the day an artist says an asset looks different on the build machine.
Off by default because it doubles every cook.

`tests/cook_determinism_test.cpp` proves the check CATCHES each drift mode with a
fake cooker per failure, because a determinism check that only ever passes cannot
be told apart from one that does nothing. It runs twice under ctest — once with
the flag on, once off — since a check that fires when disabled would double every
cook and the flag would be turned off and stay off.

**Standard headers are declared explicitly here, not inherited.** libc++ (macOS)
pulls much of the standard library in transitively and libstdc++ (Linux) does
not, so a file using `std::memcpy` with no `<cstring>` or `std::string` with no
`<string>` builds on the development machine and fails on every Linux leg. That
cost three CI round-trips one error at a time, because a build stops at the first
failure. `scripts/check_std_includes.py` now finds them all in one local pass and
runs as the `std_includes` unit test — it caught two of its author's own the
moment they were written.

**2026-11-11.** `CookService`'s cook thread starts through `engine::threads::start`
(`src/core/thread_start.h`), like every engine thread; nothing else about it changed.

**2026-12-26.** `CookService::stop()` joins it, and the editor calls it before
`runtime.shutdown()`: a cook reads through the content mount the runtime lets go
of (BUG-0316). The stop flag is set under the thread's lock (BUG-0317).
