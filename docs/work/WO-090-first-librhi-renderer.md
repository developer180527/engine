---
status: plan
id: WO-090
title: The third renderer on librhi — a provider beside bgfx and wgpu, the forward pipeline ported pass by pass, each bgfx assumption removed where the port meets it
program: renderer
priority: P1
size: L
state: todo
depends: [WO-146]
contracts: [renderer, gpu-seam]
touches:
  - .gitmodules
  - third_party/librhi
  - CMakeLists.txt
  - src/CMakeLists.txt
  - tests/CMakeLists.txt
  - tests/librhi_pin_test.cpp
  - src/runtime/runtime_boot.cpp
  - src/runtime/runtime.h
  - src/project/provider_resolve.cpp
  - src/assets/cookers/shader/
  - src/assets/cookers/material/
  - src/render/
  - src/editor/imgui/
source: conversation 2026-11-26 ("fix the engine first, or build a AAA renderer first?"); the RHI migration and phase plans, G3 and G4 (strangle, never rewrite; removed, in git history); WO-027's split; librhi at eafb2e6 (ABI 0.51)
---
## Why
The owner set the order on 2026-12-08: bgfx first, wgpu second (WO-146), librhi third. WO-146 builds what a second renderer needs (the provider beside bgfx, the Slang cook per renderer, materials and meshes in the general form, the image comparison), so this order ports onto a seam two renderers have proven, and keeps what only librhi has: bindless tables, ray tracing and mesh shaders, which WebGPU does not offer. Its first slice (librhi pinned and built) is done and stays.

librhi (github.com/developer180527/librhi) is the engine's bindless GPU API over Metal 4, Vulkan 1.3 and D3D12, and it has never had a real consumer; its own freeze gate lists one. The engine has one renderer, and everything around it is shaped by bgfx: shaders are bgfx `.sc` cooked by `shaderc`, materials name texture slots, meshes carry bgfx's vertex layout, the editor's ImGui draws through bgfx, and the pipeline stops at 4 096 draws because per-draw uniforms fill Metal's fixed 8 MB scratch (`ForwardPipeline::kMaxDrawsPerFrame`).

Generalising the engine first, with no second renderer, is guessing at abstractions; a full render graph or GPU-driven renderer first would inherit those assumptions or work around them, and runs for months before it is compared with anything. So the order is the one `migration.md` already sets: a librhi renderer that does exactly what today's does, beside bgfx, chosen per project, and each bgfx assumption removed at the moment the port reaches it, with bgfx still working after every commit. The render graph, GPU-driven culling and ray tracing (G5 to G8) come after, onto a seam that has been proven by two renderers.

Not blocked by librhi's ABI being unfrozen: the engine builds librhi from source in the same build, so header and library cannot disagree. librhi is pinned to one commit and moved on purpose.

## Done when
- [x] librhi pinned as a dependency at one commit, built from source with the engine on macOS, `RHI_BUILD_TESTS` off; the pinned commit and its ABI version recorded in this order's log; the Null backend used for headless tests
- [ ] a `renderer-forward-rhi` provider (manifest, macOS first) chosen in `project.json` beside `forward-bgfx`, that opens the engine's window through `librhi_present`, clears it and draws one triangle; refused by name on a platform it was not built for (WO-086)
- [ ] shaders: one Slang source per current shader, cooked per renderer (bgfx `.sc` for bgfx, SPIR-V and metallib for librhi) through the shader cooker and DDC; the cooked shader names its renderer, so a mismatched one is refused at load by name (G3)
- [ ] materials name their textures; which slot or bindless index each lands in is the renderer's choice. The bgfx renderer still reads today's `.cmat` files unchanged
- [ ] meshes: the cook defines the vertex format, bgfx reads it as a vertex layout and librhi pulls it by index in the shader; both draw the same mesh from the same cooked file
- [ ] the forward pipeline ported pass by pass (shadow, opaque, output): per-draw data in a buffer indexed by the draw ID, no per-draw uniforms (G4)
- [ ] the two renderers compared on the same scene: the images match within a stated tolerance (a readback test), and the submit counters and GPU time are recorded side by side
- [ ] the 4 096-draw ceiling gone from the librhi renderer, shown by a scene of 20 000 unbatched draws, measured with `render_submit_bench`'s method
- [ ] the editor's ImGui drawn through whichever renderer the project uses (or the editor-viewport study's answer from WO-075, if it says otherwise)
- [ ] librhi passes both parts of `renderer_conformance` (protocol, and the picture WO-145 adds) beside bgfx; what bending the contract took is recorded here (Godot's RenderingDevice, built against Vulkan alone, bent for D3D12 and Metal; research 2026-12-08). The freeze itself is WO-145's: a third renderer with different constraints

## Contract
Nothing: a project that does not choose it gets exactly what it gets today, because `forward-bgfx` stays the default and renders as before after every commit. Each bgfx assumption is replaced in the same commit that makes both renderers use the general form.

## Not in scope
- Removing bgfx: only after the librhi renderer wins on real hardware, on a real scene, with tests green (`migration.md` step 5), a later order.
- Windows and Linux for this provider: the backends exist in librhi, but the first port is macOS, where it is tested. They follow on the same code once the farm or a rented box can run them (G0b).
- The render graph, GPU-driven culling, ray tracing, mesh shaders (G5 to G8): each its own order, after this one.
- Parallel recording: measured at 0.41 ms for 4 000 unbatched draws (`render_submit_bench`, 2026-11-26); librhi records lists on many threads when a renderer needs it, and this one does not yet.

## Log
- 2026-12-08 claimed by claude. The owner had WO-105 and WO-124 active, which listed the root and test `CMakeLists.txt` whole; with the owner's agreement their entries were narrowed to what is left in each (WO-124's root wiring and WO-105's test registrations are done), so WO-090 can list them.
- 2026-12-08 slice 1: librhi is the submodule `third_party/librhi`, pinned at eafb2e6 (origin/main, ABI 0.51), built from source in the engine's tree by `src/CMakeLists.txt` with `RHI_BUILD_TESTS` off, `EXCLUDE_FROM_ALL` (nothing compiles until a target links `rhi::rhi`). `ENGINE_WITH_LIBRHI` is ON on Apple, OFF elsewhere. The root `CMakeLists.txt` enables OBJCXX on Apple: librhi's Metal backend needs it, and CMake writes a language's rules only when the top directory enables it. `librhi_pin_test` checks the library's ABI against the header's, makes and destroys a Null device, and sees another ABI major refused; a static_assert fails the build when the pin moves without the test.
- 2026-12-08 found: since Xcode 26 the Metal compiler is a separate download, and an Xcode update removes it (this Mac, Xcode 27B47: "uninstalled"). librhi checks only the SDK, so its build failed compiling its own kernels. The engine now asks `xcrun metal` and builds librhi with the Null backend, with a warning naming `xcodebuild -downloadComponent MetalToolchain`, instead of failing. The check belongs in librhi's own configure too; when librhi takes it, this one goes.
- 2026-12-08 found: librhi was a private repository while every CI job checks out submodules recursively; the owner chose to make it public, as libgui is; the submodule must not be pushed before it is, or CI fails at checkout.
- 2026-12-08 the Metal compiler fetched on this Mac (owner's go-ahead): librhi builds with its Metal 4 backend under the engine's flags; the first item is done.
- 2026-12-08 a librhi triangle renderer was written (a provider, a CAMetalLayer surface, offscreen drawing, read-back, a test) and dropped uncommitted: the owner set the order bgfx, wgpu (WO-146), librhi. The parts that are not librhi's go into WO-146. This order is released and waits on WO-146.

