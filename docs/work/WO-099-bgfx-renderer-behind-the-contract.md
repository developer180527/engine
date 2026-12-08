---
status: plan
id: WO-099
title: The bgfx renderer behind EngRendererProvider, as renderer #1, the same pixels
program: renderer
priority: P1
size: L
state: todo
depends: [WO-075, WO-098]
contracts: [renderer-provider, renderer]
touches:
  - src/render/renderer.h
  - src/runtime/runtime_boot.cpp
  - src/render/renderer_interface.h
source: DR-0039; the renderer-contract plan §5 step 3 (removed 2026-12-08, in git history)
---
## Why
DR-0039 decided the contract, and only the null renderer implements it. The runtime still drives the bgfx renderer through `IRenderer`, which hands it the engine's bgfx-handle registries and asks for `homogeneousDepth`.

## Done when
- [ ] the runtime drives renderers through `EngRendererProvider` only: extract and present each frame, surfaces for the window and the scene and game targets, the null renderer when the project chooses `none`
- [ ] the bgfx renderer passes `tests/renderer_conformance/`, with a window given on CI machines that have a display
- [ ] the four GPU registries are the bgfx renderer's own, filled from acquired asset bytes (`acquire_asset`), and no engine header names a `gpu::` handle
- [ ] the same pixels: WO-098's golden images unchanged, and the 50 000-object fuzz scene's frame time within its budget
- [ ] `IRenderer` and the old `NullRenderer` removed, or what still needs them recorded here

## Contract
Nothing: a project choosing `none` gets `engRendererNoneProvider`, which draws nothing and keeps every rule, as now. `renderer` (the as-built `IRenderer`) ends; `renderer-provider` gets its first real implementation.
