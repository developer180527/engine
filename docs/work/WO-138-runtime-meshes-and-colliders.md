---
status: plan
id: WO-138
title: Meshes made at run time — create and update from vertex data, with a collider from the same data
program: providers
priority: P2
size: M
state: todo
depends: []
touches:
  - include/eng/eng_assets.h
  - include/eng/eng_physics.h
  - src/capi/
source: owner 2026-12-08 (water and procedural-building plugins)
---
## Why
Code can only load meshes from cooked files (`engLoadMesh`). A water surface, a building generated at run time, a destructible wall or a terrain chunk needs a mesh made from its own vertices, updated as it changes, and often a collider of the same shape.

## Done when
- [ ] `engCreateMesh(world, desc, &mesh)`: positions, normals, uvs (optional tangents, colours), 16- or 32-bit indices, sub-meshes with a material each; bounds computed
- [ ] `engUpdateMesh`: whole or a range; a dynamic mesh updated every frame costs one upload, measured on a 64×64 water grid
- [ ] `engCreateMeshCollider` (static triangle mesh) and `engCreateConvexCollider`, from the same arrays; a body uses one like any shape
- [ ] a made mesh is not saved in a scene (as made materials are not); the editor says so on the entity
- [ ] refusals by name: too many vertices, indices out of range, non-finite values
- [ ] **Proof:** a test builds a box mesh and collider at run time, drops a body on it, and the body rests on top; the same through Lua

## Not in scope
Skinned meshes made at run time. Navigation meshes rebaked at run time.
