---
status: plan
id: WO-144
title: An asset's identity travels with it — a committed sidecar holds its UUID, the database is a cache, prefabs referenced by UUID
program: providers
priority: P1
size: M
state: done
done: 2026-12-19
evidence: "asset_clone_proof (two clones, same uuids and cooked bytes), asset_identity_test, prefab_test 10, engine_asset_sidecars; DR-0049"
depends: []
contracts: [prefab-format]
touches: [modules/assetlib/, src/scene/entity_serializer.h, src/assets/prefab.h, docs/contracts/prefab-format.md]
source: research 2026-12-08 (Unity's committed .meta guid; Godot 4.4's .uid sidecars, a retrofit after path references broke on moves; Unreal's path references and redirectors, its longest-running regret)
---
## Why
An asset's UUID is made on its first scan (`modules/assetlib/src/registry/scanner.cpp`) and kept only in assetlib's SQLite database under `.cache/`, which git ignores. Since 2026-12-12 (WO-157) a new asset's UUID is derived from its project-relative path, so every clone agrees until a file moves; after a move on one machine, the others still differ: a scene saved on one machine carries a UUID another cannot resolve, so references fall back to the path and every resave rewrites the UUID. Move detection by content hash works on one machine, and only for a file unchanged by the move. Prefab instances name their file by path alone (`"prefab": {"path": ...}`). Nothing breaks yet only because the Last Rotor's scenes use primitives and material names; the first real model, or a second person, starts it. Every engine that referenced by path paid for it later.

## Done when
- [x] **Decided** (a decision record): a sidecar per source asset (`barrel.glb.asset`, the Unity and Godot 4.4 way) or one committed table; the sidecar unless measurement says otherwise. It holds the UUID now and the asset's import settings when they move out of the database
- [x] **Committed identity:** the scan reads the UUID from the sidecar; an asset with none gets one, written at once; the database is rebuilt from sidecars and is a cache that can always be deleted
- [x] **Existing projects:** the first scan writes sidecars from the UUIDs its database already holds, so this machine's scenes keep resolving
- [x] **Moves and copies:** the editor moves a sidecar with its asset; an asset moved outside the editor with its sidecar keeps its UUID; a copied pair (two files, one UUID) keeps the UUID on the original path and gives the copy a new one, saying so; an orphaned sidecar is reported, never silently deleted
- [x] **Prefab instances** referenced as `{uuid, path}` like other assets; `prefab-format.md` updated
- [x] **The engine's own assets** have fixed UUIDs in the repository, not ones made per machine
- [x] **Proof:** a sample project cloned into a temporary folder with no `.cache` loads every scene with no path fallback; a test moves a model and a prefab outside the editor and every reference still resolves

## Contract
Nothing: a prefab instance saved with a path alone still loads by its path and is written with its UUID on the next save.

## Not in scope
Import settings moved into the sidecar (follows the decision). Assets shared between projects.

## Log
- 2026-12-19 slice 1 (DR-0049): `<file>.asset` sidecars, read and written by `AssetRegistry::scan` (`modules/assetlib/src/registry/scanner.cpp`); the editor's Assets panel hides them, and its Rename and Delete take them along (Duplicate does not: the copy is a new asset). `asset_identity_test` (a clone with no cache, a move with an edit, a copied pair, an older cache, a differing sidecar, orphaned and malformed ones, the panel); ignoring sidecars fails 8 of its checks. The Last Rotor's `title.jpg.asset` written from this machine's cache. Not yet: prefab instances by uuid, the engine's own assets (scanned as `../`, so their uuids still depend on where a project sits), the clone proof on a sample project. Not measured: the warm scan now reads one small file per asset.
- 2026-12-19 slice 2. A warm scan of 5 000 assets (`asset_scan_bench`, Release): 79 ms before sidecars, 200 ms reading every one, 113 ms now: a sidecar is opened only when its stamp moved (`sidecar_stamp`, schema 3), one stat per file (libc++ cached nothing: two), the orphan check by the walk, relative paths by substring. What is left is one stat per sidecar, the cost of seeing a pulled one. Cold (writing them): 233 to 865 ms, once. Prefab instances `{uuid, path}`: resolved before expand in a scene's load and cook, stamped after collapse (`prefab_test` 10; without the resolve, 3 fail). The sidecar reader is `assetlib/sidecar.h`, header-only.
- 2026-12-19 slice 3. The engine's 27 assets (`shaders/`) carry committed sidecars: no scan writes theirs (they sit outside every project), so `scripts/asset_sidecars.py` does, and its `--check` is the test `engine_asset_sidecars`. A project's cache moves its engine records onto them on its next scan ("Identity: ... as its sidecar says"), one recook. The Last Rotor's six materials have theirs. Proof: `asset_clone_proof` (`scripts/clone_proof.py`) copies the Last Rotor's committed files into two folders at different depths, no `.cache`, cooks each: all 33 assets (27 the engine's) have their sidecar's uuid, the cooked town is the same 9 399 bytes, nothing written outside `.cache`; without the engine's sidecars it fails, each clone naming them from its own `../` path. Found: `last_rotor_export_town` read every file in `assets/materials/` as a material, a sidecar too; now `.material` only.
