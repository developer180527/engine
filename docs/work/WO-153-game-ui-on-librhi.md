---
status: plan
id: WO-153
title: A game's UI drawn by the librhi renderer — the screen UI and UI panels, compared with bgfx and wgpu
program: renderer
priority: P2
size: M
state: done
done: 2026-12-09
evidence: librhi_ui_conformance_test (43 scenes against libgui's reference), renderer_compare_test (three UI cases, librhi against wgpu: 0.000%, worst 0), librhi_renderer_test
claimed: 2026-12-09
owner: claude
depends: [WO-090]
contracts: [renderer]
touches:
  - src/render/librhi/
  - src/render/ui/shaders/
  - src/CMakeLists.txt
  - tests/CMakeLists.txt
  - tests/renderer_compare_test.cpp
  - tests/librhi_renderer_test.cpp
  - tests/wgpu_ui_conformance_test.cpp
source: the gap WO-090's close left (owner, 2026-12-09: "write an order for librhi's game UI")
---
## Why
WO-090 put the forward pipeline on librhi, but its UI methods still answer as the null renderer does: `prepareUi` refuses, so a game's HUD and console are not drawn on a `forward-librhi` project, and the runtime says so. WO-148 drew the same libgui output on wgpu and held it to bgfx's picture; nothing is waiting on WO-100 here, because a game's UI goes through `IRenderer`'s UI methods today (only the editor's UI waits for the `ui` part: WO-151).

What librhi changes: no vertex buffers and no bind groups. libgui's mesh vertex (36 floats, `libgui_check.h`'s table) is pulled by index from a buffer, and its glyph and image textures are reached by bindless index, so the shader is `libgui_ui.slang`'s code (bgfx's and wgpu's, the same arithmetic) with librhi's entry points, not a port.

## Done when
- [x] the screen UI drawn by the librhi renderer over the scene, after the output pass (linear on an extended-range surface, as wgpu's), libgui's mesh pulled by index (32-bit indices, a base vertex per chunk, premultiplied blend), atlas pages rewritten on a version change, per-frame buffers waited on before reuse; images through `createUiImage`/`destroyUiImage`
- [x] UI panels: `prepareUiPanel` renders a Ui into a texture the seam adopts, registered with a material and drawn on a surface in the world
- [x] libgui's conformance scenes drawn by librhi against libgui's CPU reference, as `wgpu_ui_conformance_test` does, within its tolerance
- [x] `renderer_compare_test`'s UI cases (an empty world, over a lit scene, a panel in the world) drawn on librhi and held to wgpu's image by the same rule

## Contract
Nothing: the UI methods are `IRenderer`'s, unchanged; a librhi project's HUD draws where today it is refused by name.

## Log
- 2026-12-09 written when WO-090 closed.
- 2026-12-09 done. `ui/shaders/libgui_librhi.slang` is libgui_ui.slang's code with librhi's entry points: the vertex pulled as 14 float2s, the texture and sampler bindless, the globals in root constants. `librhi/librhi_ui.cpp` mirrors wgpu's pass: per-frame-set upload buffers, atlas pages copied in the frame's list, a base vertex per chunk. Panels are adopted by the seam (`librhigpu::adoptTexture`). wgpu's conformance cases moved to `tests/ui_conformance_scenes.h`, shared by both tests. Mutations caught: no blending, no base vertex, atlas never rewritten, linear output ignored, texture never rebound, alone not cleared.
