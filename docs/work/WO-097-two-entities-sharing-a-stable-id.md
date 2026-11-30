---
status: plan
id: WO-097
title: Two entities sharing a stable id — found, refused or renumbered, never resolved to one of them in silence
program: providers
priority: P2
size: S
state: todo
depends: []
touches:
  - src/runtime/runtime_sim.cpp
  - src/components/entity_id_util.h
source: WO-096 part 3 (2026-11-30). A headless run of fps_shooter before its port showed every zombie with the template's stable id.
---
## Why
A stable id (`EntityId`) is what save files and the step's command window name an entity by. `EngineRuntime::resolveStableId` returns the first entity it finds with the id, and nothing checks that the id is unique.

Measured on 2026-11-30, in fps_shooter's game module before its port to the C API:
- it cloned its zombie template with flecs' own `clone()`, which copies `EntityId`;
- every zombie then had the template's id (#320 in a probe of a 60-second headless run);
- a character move is composed through the command window, which resolves the stable id, so every zombie's move went to the template. No zombie ever moved, and nothing said why.

`engCloneEntity` (WO-096) gives each copy its own id, so the ported game is right. But any C++ code that still copies an entity with flecs, and any scene file whose ids were hand-merged, can do it again.

## Done when
- [ ] the case is reproduced in a test: two live entities with one stable id, a move submitted for it
- [ ] the engine notices: when two live entities share a stable id it says so once, naming both, and either refuses the command or gives the newer entity a fresh id (decided in this order and recorded in its log)
- [ ] a scene loaded with two entities of one id still renumbers the second one, as `beginEntity` does today, and the test shows it

## Contract
Nothing changes for a world whose stable ids are unique, which is every world the engine itself makes.

## Not in scope
Making flecs' `clone()` aware of `EntityId`. Kits are moving off flecs (DR-0029), and `engCloneEntity` is their clone.
