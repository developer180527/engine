---
status: plan
id: WO-125
title: Navigation meshes baked where they belong: in code, at cook time, in the editor, and again when a door opens
program: assets
priority: P2
size: L
state: todo
depends: []
touches:
  - include/eng/eng_nav.h
  - src/capi/eng_play.cpp
  - src/runtime/runtime.cpp
  - src/runtime/services/nav_service.cpp
  - tests/eng_play_test.cpp
source: the owner, 2026-12-06 ("nav mesh baking as a separate WO"), after WO-124 found nothing ever baked one (BUG-0254)
---
## Why
Recast and Detour were in the engine with no bake anywhere: every game's paths were empty until WO-124 added `engNavBuild`. That call serves a level built in code. A scene made in the editor has nowhere to bake its mesh. A door that opens leaves a stale mesh, and every static body counts, roofs included. WO-068 also wants Recast's builder out of the shipped player. The baking gets one owner, so the game does not grow a nav system of its own.

## Done when
- [x] **In code:** `engNavBuild(world, desc)` bakes from the world's static bodies, as physics makes them, with the agent's size (BUG-0254, `eng_play_test`)
- [ ] **What counts:** a static body is walked on or walked round unless it is marked out (a nav flag on the body, or a layer), so a roof a zombie can never reach does not become walkable
- [ ] **At cook time:** a cooked scene carries its mesh, baked from its static bodies with the project's agent settings, and loads with it: `engNavReady` is true after a scene load, with no call
- [ ] **In the editor:** Bake Navigation, a view of the mesh in the viewport, and a mesh marked stale when a static body moves
- [ ] **Doors:** an obstacle that opens and closes (a door, a barricade) changes the paths without a full bake (Detour's tile cache, or tiles rebuilt), pinned by a test that walks a door shut and open
- [ ] **Large worlds:** a tiled mesh, so a bake or rebuild touches only the tiles that changed
- [ ] **Queries:** decided and written, whether paths need a running simulation (today they do and the bake does not)
- [ ] **Shipped player:** with WO-068, decided whether the builder ships for `engNavBuild`, or a shipped player loads only cooked meshes and the call is refused there

## Contract
`include/eng/eng_nav.h`: what a bake reads, what it refuses, and when a mesh is replaced.

## Not in scope
Crowds and avoidance between agents (Detour's crowd), off-mesh links (jumps, ladders), several agent sizes in one world. Each gets its own order when a game asks for it.

## Log
- 2026-12-06 in code, landed under WO-124: `engNavBuild` and `EngNavBuildDesc`. Each static body becomes a box of triangles at its world pose. The Last Rotor's town square bakes to 93 polygons, and its zombies path round houses and wrecks. The bake's log printed "1 polys" for any mesh; it prints the polygon count now.
