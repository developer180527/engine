---
status: decided
id: DR-0049
title: An asset's identity is a committed sidecar beside it; the database is a cache
date: 2026-12-19
source:
  - archive:docs/work/WO-144-asset-identity-is-committed.md
---

## Decided
Each source asset has `<file>.asset` beside it, a commented text file holding its uuid (`uuid = "..."`), committed
and moved with it. The registry's SQLite database under `.cache/` is rebuilt from the sidecars and can always be
deleted. A sidecar that differs from the database wins; a copied pair's copy gets a new uuid; an orphan is reported,
never deleted. Import settings move into the sidecar when they leave the database.

## Rejected
- **One committed table** (`assets.lock`): every added asset edits one shared file, so two people adding assets
  conflict; a sidecar's conflicts stay with its own asset.
- **Paths as identity, with redirectors** (Unreal): every move leaves a redirector to clean up.

## Why
A uuid only in a local cache differs between machines after a move, so a scene saved on one cannot resolve its
references on another. Unity's `.meta` and Godot 4.4's `.uid` are the same answer; Godot retrofitted it.

## What would reverse it
Sidecars measured costing a warm scan more than the database it replaces saves.
