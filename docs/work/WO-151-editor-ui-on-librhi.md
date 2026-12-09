---
status: plan
id: WO-151
title: The editor's UI drawn on librhi through WO-100's `ui` part — the editor's screenshot compared with bgfx's
program: renderer
priority: P2
size: S
state: todo
depends: [WO-100]
contracts: [renderer-provider]
touches:
  - src/render/librhi/
  - shaders/librhi/
  - tests/CMakeLists.txt
source: WO-090's editor item, split out 2026-12-09 (owner: "split them out and close WO-090")
---
## Why
WO-090 put the forward pipeline on librhi, held to wgpu's image scene by scene. Its editor item asked for the editor's ImGui on librhi "or the editor-viewport study's answer, if it says otherwise", and the study does: the renderer draws the editor's UI through WO-100's `ui` part, and that UI is libgui (WO-105), ImGui being removed (WO-106). So there is nothing on librhi to implement against until WO-100 has the part on bgfx, as WO-150 says for wgpu.

## Done when
- [ ] the librhi renderer implements the `ui` part as WO-100 settles it, drawing libgui's output with no bindings (its glyph and image textures by bindless index, its vertices pulled)
- [ ] the editor runs on a `forward-librhi` project, tool windows and viewports included, and its screenshot is compared with the same editor on bgfx within a stated tolerance

## Contract
Nothing: until it lands, the editor on a `forward-librhi` project is refused by name, as on any renderer without `CAP_EDITOR` (BUG-0277, WO-100).

## Log
- 2026-12-09 split from WO-090.
