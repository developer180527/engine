---
status: plan
id: WO-148
title: The UI drawn by the wgpu renderer — the game's screen UI and panels now, the editor's through WO-100's `ui` part
program: renderer
priority: P2
size: M
state: done
done: 2026-12-09
evidence: wgpu_ui_conformance_test (41 conformance scenes, windows, atlas rewrite), renderer_compare_test (UI over an empty world, over a lit scene, a panel: 0.000% differ), wgpu_renderer_test
claimed: 2026-12-09
owner: claude
depends: [WO-146]
touches:
  - src/render/wgpu/
  - src/render/ui/
  - src/render/wgpu/wgpu_gpu.cpp
  - src/render/wgpu/wgpu_gpu.h
  - src/runtime/renderer-forward-wgpu.provider.json
  - src/runtime/runtime_boot.cpp
  - src/CMakeLists.txt
  - tests/CMakeLists.txt
  - tests/libgui_bgfx_render_test.cpp
  - tests/renderer_compare_test.cpp
  - tests/wgpu_renderer_test.cpp
  - tests/wgpu_ui_conformance_test.cpp
source: WO-146's editor UI item, split out 2026-12-09 (owner: "split the three into their own orders")
---
## Why
On `forward-wgpu` a game draws its world and no UI: libgui is drawn only through bgfx (`render/ui/libgui_bgfx.cpp`, `renderer/ui.cpp`: the screen UI over everything, panels into textures). A game whose HUD vanishes when the project changes renderer cannot ship on it. The editor's UI is the same libgui output, and WO-100 decides how a renderer is handed it (the `ui` part); WO-100 waits on WO-099 and WO-105.

## Done when
- [x] libgui's output drawn by the wgpu renderer (a Slang port of the libgui shaders, its glyph and image textures through the upload seam): the game's screen UI over the scene, and UI panels into textures shown on planes
- [x] the same screens drawn by both renderers read back and compared, as `renderer_compare_test` does for scenes, within a stated tolerance

## Log
- 2026-12-09 split from WO-146. The game's UI can start now; the editor's waits on WO-100.
- 2026-12-09 the game's UI on wgpu. `ui/shaders/libgui.slang` ports `vs_libgui.sc`/`fs_libgui.sc` line for line; `wgpu/wgpu_ui.cpp` draws libgui's mesh (32-bit indices, the whole vertex array once, a base vertex per chunk, premultiplied blend, atlas pages R8 rewritten on a version change, per-frame buffer slots). The screen UI follows the output pass (linear on an HDR surface; offscreen only with `setScreenUiOnGameView`, as bgfx); panels are sRGB targets adopted by the seam (`wgpugpu::adoptTexture`), registered as textures with a material, drawn before the scene. bgfx's checks of libgui's ABI and vertex moved to `ui/libgui_check.h`, shared. Proof: `wgpu_ui_conformance_test` draws libgui's 41 conformance scenes (scales 1, 1.5, 2; chunked), two windows and an atlas rewrite against libgui's CPU reference, all within 3 per channel over 0.2% (the worst, polygons at 1.5x, as bgfx's own); `renderer_compare_test` compares UI over an empty world, over a lit scene and a panel in the world with bgfx: 0.000% differ; `wgpu_renderer_test` covers refusal offscreen, a stray Ui, a panel's texture and material freed, images. Mutations caught: linear output ignored, no base vertex, no blending, atlas never rewritten, alone not cleared. `samples/hud_game` built against `forward-wgpu` shows its HUD and console panel in a window. The editor's item waits on WO-100.
- 2026-12-09 closed by the owner's word; the editor's UI on wgpu, which waits on WO-100, split out as WO-150.
