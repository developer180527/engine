---
status: plan
id: WO-150
title: The editor's UI drawn on wgpu through WO-100's `ui` part — the editor's screenshot compared with bgfx's
program: renderer
priority: P2
size: S
state: todo
depends: [WO-100]
contracts: [renderer-provider]
touches:
  - src/render/wgpu/
  - tests/CMakeLists.txt
source: WO-148's editor item, split out 2026-12-09 (owner: "split the editor item and close WO-148")
---
## Why
WO-148 put a game's UI on wgpu: libgui's mesh drawn by `wgpu/wgpu_ui.cpp` from `ui/shaders/libgui.slang`, compared with bgfx. The editor's UI is the same libgui output, but how a renderer is handed it is WO-100's `ui` part, which bgfx implements first (WO-100 waits on WO-099 and WO-105). Until then the editor draws through bgfx itself, and there is nothing on wgpu to implement against.

## Done when
- [ ] the wgpu renderer implements the `ui` part as WO-100 settles it, drawing with WO-148's pass (no second port of the shaders)
- [ ] the editor runs on a `forward-wgpu` project, tool windows and viewports included, and its screenshot is compared with the same editor on bgfx within a stated tolerance

## Contract
Nothing: until it lands, the editor on a `forward-wgpu` project is refused by name, as on any renderer without `CAP_EDITOR` (WO-100); the `ui` part is then offered by wgpu as by bgfx.

## Log
- 2026-12-09 split from WO-148, whose game UI is done.
