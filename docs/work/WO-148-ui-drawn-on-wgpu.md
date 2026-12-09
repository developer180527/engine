---
status: plan
id: WO-148
title: The UI drawn by the wgpu renderer — the game's screen UI and panels now, the editor's through WO-100's `ui` part
program: renderer
priority: P2
size: M
state: todo
depends: [WO-146]
touches:
  - src/render/wgpu/
  - src/render/ui/
  - src/render/renderer/ui.cpp
  - shaders/
  - tests/CMakeLists.txt
source: WO-146's editor UI item, split out 2026-12-09 (owner: "split the three into their own orders")
---
## Why
On `forward-wgpu` a game draws its world and no UI: libgui is drawn only through bgfx (`render/ui/libgui_bgfx.cpp`, `renderer/ui.cpp`: the screen UI over everything, panels into textures). A game whose HUD vanishes when the project changes renderer cannot ship on it. The editor's UI is the same libgui output, and WO-100 decides how a renderer is handed it (the `ui` part); WO-100 waits on WO-099 and WO-105.

## Done when
- [ ] libgui's output drawn by the wgpu renderer (a Slang port of the libgui shaders, its glyph and image textures through the upload seam): the game's screen UI over the scene, and UI panels into textures shown on planes
- [ ] the same screens drawn by both renderers read back and compared, as `renderer_compare_test` does for scenes, within a stated tolerance
- [ ] the editor's UI drawn through the `ui` part on wgpu once WO-100 has it on bgfx (the editor's screenshot compared)

## Log
- 2026-12-09 split from WO-146. The game's UI can start now; the editor's waits on WO-100.
