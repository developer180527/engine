---
status: plan
id: WO-146
title: The second renderer on wgpu — a provider beside bgfx, the forward pipeline ported pass by pass, each bgfx assumption removed where the port meets it
program: renderer
priority: P1
size: L
state: active
claimed: 2026-12-08
owner: claude
depends: [WO-071, WO-075]
contracts: [renderer, gpu-seam]
touches:
  - .gitmodules
  - third_party/wgpu-native
  - cmake/EngineWgpu.cmake
  - src/CMakeLists.txt
  - src/render/wgpu/
  - src/runtime/renderer-forward-wgpu.provider.json
  - src/runtime/runtime_boot.cpp
  - src/project/project_context.h
  - src/project/info.md
  - src/render/info.md
  - scripts/engine_audit.py
  - tests/CMakeLists.txt
  - tests/wgpu_renderer_test.cpp
  - src/assets/cookers/shader/
  - src/assets/cookers/material/
source: owner 2026-12-08 ("the first renderer is bgfx, the second wgpu, the third librhi"); WO-090 (its plan, which this order takes over as the second renderer); wgpu-native v29.0.1.1 (gfx-rs/wgpu-native, webgpu.h)
---
## Why
The engine has one renderer, and everything around it is shaped by bgfx: shaders are bgfx `.sc` cooked by `shaderc`, materials name texture slots, meshes carry bgfx's vertex layout, the editor's UI draws through bgfx, and the pipeline stops at 4 096 draws because per-draw uniforms fill Metal's fixed 8 MB scratch (`ForwardPipeline::kMaxDrawsPerFrame`). Generalising the engine with no second renderer is guessing at abstractions.

The owner set the order on 2026-12-08: bgfx first, wgpu second, librhi third (WO-090). wgpu is the second because one implementation reaches every target the engine wants (Metal, Vulkan, D3D12, and through WebGPU the browser), iOS and Android included (WO-132), and because WebGPU's limits are a different set of constraints from bgfx's, which is what proves the seam. Its limits are its cost: no bindless tables, no ray tracing, no mesh shaders; those stay librhi's (WO-090).

wgpu is Rust; the engine uses wgpu-native's C API (`webgpu.h`, `wgpu.h`), built from source by cargo the way libgui is (`cmake/EngineLibgui.cmake`), pinned as a submodule and moved on purpose.

## Done when
- [x] wgpu-native pinned as the submodule `third_party/wgpu-native` at one tag, built from source by cargo into the build directory (`--locked`, never into the submodule), behind `ENGINE_WITH_WGPU`; the tag and `wgpuGetVersion()` checked by a test
- [x] a `forward-wgpu` provider (manifest, macOS first) chosen in `project.json` beside `forward-bgfx`, that presents into the engine's window through a wgpu surface, clears it to the camera's colour and draws one triangle; with no window it draws into a texture of its own; `readPixels` gives the capture shape; refused by name where it is not built (WO-086)
- [ ] shaders: one Slang source per current shader, cooked per renderer (bgfx `.sc` for bgfx, WGSL for wgpu) through the shader cooker and DDC; the cooked shader names its renderer, so a mismatched one is refused at load by name (G3)
- [ ] materials name their textures; which slot or binding each lands in is the renderer's choice. The bgfx renderer still reads today's `.cmat` files unchanged
- [ ] meshes: the cook defines the vertex format, and both renderers draw the same mesh from the same cooked file
- [ ] the forward pipeline ported pass by pass (shadow, opaque, output): per-draw data in a storage buffer indexed by instance, no per-draw uniforms (G4)
- [ ] the two renderers compared on the same scene: the images match within a stated tolerance (a readback test), and the submit counters and GPU time are recorded side by side
- [ ] the 4 096-draw ceiling gone from the wgpu renderer, shown by a scene of 20 000 unbatched draws, measured with `render_submit_bench`'s method
- [ ] the editor's UI drawn through whichever renderer the project uses (or WO-100's answer, if it says otherwise)
- [ ] wgpu passes both parts of `renderer_conformance` (protocol, and the picture WO-145 adds) beside bgfx; what bending the contract took is recorded here

## Contract
Nothing: a project that does not choose it gets exactly what it gets today, because `forward-bgfx` stays the default and renders as before after every commit. Each bgfx assumption is replaced in the same commit that makes both renderers use the general form.

## Not in scope
- Removing bgfx: only after a second renderer wins on real hardware, on a real scene, with tests green, a later order.
- Windows, Linux, iOS, Android and the web for this provider: the same code, once the first port works on macOS, where it is tested (WO-132 for phones).
- Ray tracing, mesh shaders, bindless: WebGPU has none of them; librhi's renderer (WO-090).
- The render graph (WO-133), after this order proves the seam.

## Log
- 2026-12-08 claimed by claude. Takes over WO-090's plan as the second renderer (owner: bgfx, wgpu, librhi). From the dropped librhi triangle it keeps what was not librhi's: the CAMetalLayer surface, offscreen drawing, frames in flight, the read-back and its test.
- 2026-12-08 slice 1: wgpu-native is the submodule `third_party/wgpu-native` at v29.0.1.1, built by cargo (`--locked`, release) into the build directory by `cmake/EngineWgpu.cmake`, about a minute; the tag is handed to cargo as `WGPU_NATIVE_VERSION`, since a source build otherwise reports version 0. `ENGINE_WITH_WGPU` is ON on Apple with Rust. Provider `forward-wgpu` (`src/runtime/renderer-forward-wgpu.provider.json`; macOS, client, SDK `ENGINE_WGPU_DIR`, so anywhere else it is listed as not built with the reason). `WgpuRenderer` (`src/render/wgpu/`) on wgpu's C API, every struct from its `_INIT` macro: a high-performance adapter and device (errors and losses counted and logged), a surface on a CAMetalLayer it puts on the window's content view (`wgpu_surface_macos.mm`, allowed under OS-02 by name), BGRA8Unorm, FIFO unless vsync is off, cleared to the camera's colour, one triangle in WGSL (wgpu compiles it; replaced by the Slang cook). With no window it draws into its own texture, two frames in flight at most (`wgpuQueueSubmitForIndex`, `wgpuDevicePoll`). `readPixels` is the capture shape, mapped asynchronously and answered by a later call. `wgpu_renderer_test` (offscreen; exit 77 with no adapter): the pin, clear colour in the corners, the triangle with its red vertex on top, a new clear colour in the next capture, and no wgpu error through shutdown; mutation-checked (no draw, no BGRA swap, a buffer unmapped twice: each fails). Found on the way: unmapping at shutdown a buffer already unmapped (a validation error the first test did not count). Seen in a window: `engine_player` on a project with `"renderer": "forward-wgpu"`, 2560×1440 on a Retina display, Apple M4 Pro through Metal. Not yet: resize seen by eye, HDR, UI, the scene.

