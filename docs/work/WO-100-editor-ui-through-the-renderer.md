---
status: plan
id: WO-100
title: The editor's UI (libgui) and viewports drawn through the renderer's ui part, with no GPU handle in the editor
program: renderer
priority: P2
size: M
state: todo
depends: [WO-099, WO-105]
contracts: [renderer-provider]
touches:
  - include/eng/eng_renderer.h
  - src/editor/CMakeLists.txt
  - src/editor/editor_app.h
  - src/editor/panels/game_view_panel.h
  - tests/renderer_conformance/renderer_conformance.cpp
source: the editor-viewport study §4-5 (2026-11-30; removed 2026-12-08, in git history); DR-0039
---
## Why
The study settled it: the renderer draws the editor's UI (option A); a viewport is an editor-viewport surface shown by its id; the editor holds no GPU handle and asks the GPU nothing (views are lenses, DR-0039, so each renderer builds its own projection); thumbnails and previews come from the `capture` part. Sharing images across processes (option B) is not built: it is for an editor that outlives its renderer. Today the editor draws its UI through bgfx itself (ImGui now, libgui after WO-105), shows the scene and game views by bgfx texture index, and asks bgfx for `homogeneousDepth`.

## Done when
- [ ] the `ui` part in `eng_renderer.h` (the study's draft is ImGui-shaped: start from libgui's output), with its two open questions (display scale, 16- or 32-bit indices) settled by measurement and recorded here
- [ ] the bgfx renderer implements it, and the editor's libgui renderer (moved into `src/editor/` by WO-104) draws through it instead of through bgfx, tool windows included. libgui's output is one instance of six vec4s per primitive, or the same frame as triangles (28 floats a vertex) for a renderer that cannot carry six; which one the `ui` part takes is part of the 16/32-bit index question above
- [ ] the scene and game views are `ENG_SURFACE_EDITOR_VIEWPORT` surfaces, and no file under `src/editor/` names bgfx or a `gpu::` handle (an architecture-audit rule, so it stays true)
- [ ] the suite requires `ui` 1 and `capture` 1 of every renderer with `CAP_EDITOR`, and checks the texture protocol and a drawn list
- [ ] the editor looks the same: the editor's own screenshot before and after, compared

## Contract
Nothing: a renderer without `CAP_EDITOR` offers no `ui` part (query_interface returns NULL), and the editor refuses to start on it, by name. `renderer-provider` grows the `ui` part, an addition within the contract's version.

## Log
- 2026-12-02 — **Retargeted from ImGui to libgui.** The editor is moving to libgui (WO-104, WO-105) and ImGui is being deleted (WO-106). Making `imgui_bgfx.cpp` renderer-agnostic would be work on code with a removal date, so this order now waits for WO-105 and puts libgui's renderer behind the `ui` part. The study's option A (the renderer draws the editor's UI) still holds; only what it draws changed.
