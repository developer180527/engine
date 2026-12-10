---
status: plan
id: WO-100
title: The editor's UI (libgui) and viewports drawn through the renderer's ui part, with no GPU handle in the editor
program: renderer
priority: P2
size: M
state: done
done: 2026-12-11
evidence: WO-099 slice 4 (4a f30daf29; 4b, 4c); renderer_conformance (6d, 6e, 8), renderer_driver_test, editor_libgui --smoke, audit UI-02; the editor screenshot compared
depends: []
contracts: [renderer-provider]
touches: [include/eng/eng_renderer.h, src/editor/CMakeLists.txt, src/editor/editor_app.h, src/editor/panels/game_view_panel.h, tests/renderer_conformance/renderer_conformance.cpp]
source: the editor-viewport study §4-5 (2026-11-30; removed 2026-12-08, in git history); DR-0039
---
## Why
The study settled it: the renderer draws the editor's UI (option A); a viewport is an editor-viewport surface shown by its id; the editor holds no GPU handle and asks the GPU nothing (views are lenses, DR-0039, so each renderer builds its own projection); thumbnails and previews come from the `capture` part. Sharing images across processes (option B) is not built: it is for an editor that outlives its renderer. Today the editor draws its UI through bgfx itself (ImGui now, libgui after WO-105), shows the scene and game views by bgfx texture index, and asks bgfx for `homogeneousDepth`.

## Done when
- [x] the `ui` part in `eng_renderer.h` (the study's draft is ImGui-shaped: start from libgui's output), with its two open questions (display scale, 16- or 32-bit indices) settled by measurement and recorded here
- [x] the bgfx renderer implements it, and the editor's libgui renderer (moved into `src/editor/` by WO-104) draws through it instead of through bgfx, tool windows included. libgui's output is one instance of six vec4s per primitive, or the same frame as triangles (28 floats a vertex) for a renderer that cannot carry six; which one the `ui` part takes is part of the 16/32-bit index question above
- [x] the scene and game views are `ENG_SURFACE_EDITOR_VIEWPORT` surfaces, and no file under `src/editor/` names bgfx or a `gpu::` handle (an architecture-audit rule, so it stays true)
- [x] the suite requires `ui` 1 and `capture` 1 of every renderer with `CAP_EDITOR`, and checks the texture protocol and a drawn list
- [x] the editor looks the same: the editor's own screenshot before and after, compared

## Contract
Nothing: a renderer without `CAP_EDITOR` makes no editor viewport (`ENG_ERROR_UNSUPPORTED`) and the editor refuses it by name; `renderer-provider` contract 7 (WO-099).

## Log
- 2026-12-11 done inside WO-099 (slice 4, as the owner chose), so its `depends` are cleared. The `ui` part is contract 3's UI lists (WO-145): 32-bit indices in chunks of at most 65536 vertices, so 16 bits fit; `scale` is pixels per logical unit. Contract 7: editor viewports shown by `ui_surface_images`. The libgui editor draws through it, tool windows included; audit UI-02 keeps bgfx and `gpu::` out of its files (the ImGui front end until WO-106). The suite requires `CAP_UI` and `capture` 1 with `CAP_EDITOR`. The screenshot (`screencapture -l` of the window, a new project, 2560x1440) matches the pre-contract editor: editing 0 pixels differ, Play at most 1 level; the first compare found BUG-0300.
