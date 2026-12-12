---
status: plan
id: WO-144
title: An asset's identity travels with it — a committed sidecar holds its UUID, the database is a cache, prefabs referenced by UUID
program: providers
priority: P1
size: M
state: todo
depends: []
contracts: [prefab-format]
touches:
  - modules/assetlib/
  - src/scene/entity_serializer.h
  - src/assets/prefab.h
  - docs/contracts/prefab-format.md
source: research 2026-12-08 (Unity's committed .meta guid; Godot 4.4's .uid sidecars, a retrofit after path references broke on moves; Unreal's path references and redirectors, its longest-running regret)
---
## Why
An asset's UUID is made on its first scan (`modules/assetlib/src/registry/scanner.cpp`) and kept only in assetlib's SQLite database under `.cache/`, which git ignores. Since 2026-12-12 (WO-157) a new asset's UUID is derived from its project-relative path, so every clone agrees until a file moves; after a move on one machine, the others still differ: a scene saved on one machine carries a UUID another cannot resolve, so references fall back to the path and every resave rewrites the UUID. Move detection by content hash works on one machine, and only for a file unchanged by the move. Prefab instances name their file by path alone (`"prefab": {"path": ...}`). Nothing breaks yet only because the Last Rotor's scenes use primitives and material names; the first real model, or a second person, starts it. Every engine that referenced by path paid for it later.

## Done when
- [ ] **Decided** (a decision record): a sidecar per source asset (`barrel.glb.asset`, the Unity and Godot 4.4 way) or one committed table; the sidecar unless measurement says otherwise. It holds the UUID now and the asset's import settings when they move out of the database
- [ ] **Committed identity:** the scan reads the UUID from the sidecar; an asset with none gets one, written at once; the database is rebuilt from sidecars and is a cache that can always be deleted
- [ ] **Existing projects:** the first scan writes sidecars from the UUIDs its database already holds, so this machine's scenes keep resolving
- [ ] **Moves and copies:** the editor moves a sidecar with its asset; an asset moved outside the editor with its sidecar keeps its UUID; a copied pair (two files, one UUID) keeps the UUID on the original path and gives the copy a new one, saying so; an orphaned sidecar is reported, never silently deleted
- [ ] **Prefab instances** referenced as `{uuid, path}` like other assets; `prefab-format.md` updated
- [ ] **The engine's own assets** have fixed UUIDs in the repository, not ones made per machine
- [ ] **Proof:** a sample project cloned into a temporary folder with no `.cache` loads every scene with no path fallback; a test moves a model and a prefab outside the editor and every reference still resolves

## Contract
Nothing: a prefab instance saved with a path alone still loads by its path and is written with its UUID on the next save.

## Not in scope
Import settings moved into the sidecar (follows the decision). Assets shared between projects.
