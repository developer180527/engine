---
status: plan
id: WO-100
title: The editor's UI and viewports drawn through the renderer's ui part, with no GPU handle in the editor
program: renderer
priority: P2
size: M
state: todo
depends: [WO-099]
contracts: [renderer-provider]
touches:
  - include/eng/eng_renderer.h
  - src/editor/imgui/imgui_bgfx.cpp
  - src/editor/editor_app.h
  - src/editor/panels/game_view_panel.h
  - tests/renderer_conformance/renderer_conformance.cpp
source: docs/plans/editor-viewport-study.md §4-5 (2026-11-30); renderer-contract.md §5 step 4
---
## Why
The study settled it: the renderer draws the editor's UI (option A), and a viewport is an editor-viewport surface shown by its id. Today the editor draws ImGui through bgfx itself, shows the scene and game views by bgfx texture index, and asks bgfx for `homogeneousDepth`.

## Done when
- [ ] the `ui` part in `eng_renderer.h`, from the study's draft, with its two open questions (display scale, 16- or 32-bit indices) settled by measurement and recorded here
- [ ] the bgfx renderer implements it, and `imgui_bgfx.cpp` becomes a renderer-agnostic ImGui backend over it, multi-viewport windows included
- [ ] the scene and game views are `ENG_SURFACE_EDITOR_VIEWPORT` surfaces, and no file under `src/editor/` names bgfx or a `gpu::` handle (an architecture-audit rule, so it stays true)
- [ ] the suite requires `ui` 1 and `capture` 1 of every renderer with `CAP_EDITOR`, and checks the texture protocol and a drawn list
- [ ] the editor looks the same: the editor's own screenshot before and after, compared

## Contract
Nothing: a renderer without `CAP_EDITOR` offers no `ui` part (query_interface returns NULL), and the editor refuses to start on it, by name. `renderer-provider` grows the `ui` part, an addition within the contract's version.
