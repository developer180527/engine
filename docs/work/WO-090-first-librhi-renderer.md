---
status: plan
id: WO-090
title: The third renderer on librhi — a provider beside bgfx and wgpu, the forward pipeline ported pass by pass, each bgfx assumption removed where the port meets it
program: renderer
priority: P1
size: L
state: active
claimed: 2026-12-09
owner: claude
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
  - src/runtime/renderer-forward-librhi.provider.json
  - src/runtime/renderer-forward-wgpu.provider.json
  - src/project/project_context.h
  - cmake/EngineSlang.cmake
  - scripts/engine_audit.py
  - tests/librhi_renderer_test.cpp
  - src/assets/cookers/shader/
  - modules/assetlib/include/assetlib/shader_asset.h
  - modules/assetlib/src/formats/shader_asset.cpp
  - tests/shader_cooker_test.cpp
  - tests/slang_shader_cook_test.cpp
  - shaders/librhi/
  - src/render/gpu.h
  - src/render/gpu_backend.h
source: conversation 2026-11-26 ("fix the engine first, or build a AAA renderer first?"); the RHI migration and phase plans, G3 and G4 (strangle, never rewrite; removed, in git history); WO-027's split; librhi at eafb2e6 (ABI 0.51)
---
## Why
The owner set the order on 2026-12-08: bgfx first, wgpu second (WO-146), librhi third. WO-146 builds what a second renderer needs (the provider beside bgfx, the Slang cook per renderer, materials and meshes in the general form, the image comparison), so this order ports onto a seam two renderers have proven, and keeps what only librhi has: bindless tables, ray tracing and mesh shaders, which WebGPU does not offer. Its first slice (librhi pinned and built) is done and stays.

librhi (github.com/developer180527/librhi) is the engine's bindless GPU API over Metal 4, Vulkan 1.3 and D3D12, and it has never had a real consumer; its own freeze gate lists one. WO-146 and WO-147 removed most of what tied the engine to bgfx: every shader is Slang, cooked per renderer and naming its renderer; materials name their textures; the cooked mesh's vertex flags are the vertex format; the upload seam dispatches to the running renderer; extraction is shared. What librhi needs beyond wgpu: no vertex buffers at all (a vertex shader pulls its data by index), resources reached by bindless index rather than bind groups, a metallib or SPIR-V cook profile, and reversed-Z depth by default.

Generalising the engine first, with no second renderer, is guessing at abstractions; a full render graph or GPU-driven renderer first would inherit those assumptions or work around them, and runs for months before it is compared with anything. So the order is the one `migration.md` already sets: a librhi renderer that does exactly what today's does, beside bgfx, chosen per project, and each bgfx assumption removed at the moment the port reaches it, with bgfx still working after every commit. The render graph, GPU-driven culling and ray tracing (G5 to G8) come after, onto a seam that has been proven by two renderers.

Not blocked by librhi's ABI being unfrozen: the engine builds librhi from source in the same build, so header and library cannot disagree. librhi is pinned to one commit and moved on purpose.

## Done when
- [x] librhi pinned as a dependency at one commit, built from source with the engine on macOS, `RHI_BUILD_TESTS` off; the pinned commit and its ABI version recorded in this order's log; the Null backend used for headless tests
- [x] a `forward-librhi` provider (manifest, macOS first) chosen in `project.json` beside `forward-bgfx` and `forward-wgpu`, that opens the engine's window through `librhi_present`, clears it and draws one triangle; refused by name on a platform it was not built for (WO-086)
- [x] shaders: the shader cooker's librhi profile (metallib on Apple; SPIR-V and DXIL with the Vulkan and D3D12 ports) through the DDC, the cooked shader naming `librhi`, so a bgfx or wgpu one is refused at load by name (G3, as WO-146 did for wgpu)
- [x] materials: their named textures (WO-146) reach a librhi shader as bindless indices the renderer chooses; no bind groups
- [ ] meshes: librhi pulls the cooked vertex format (the mesh's flags, WO-146) by index in the shader, from the upload seam's buffers (a librhi backend in `gpu_backend.h`), the vertex and instance indices read through librhi's `rhi_vertexIndex`/`rhi_instanceIndex`; all three renderers draw the same mesh from the same cooked file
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
- 2026-12-09 claimed again by claude, WO-146 done.
- 2026-12-09 slice 2, the provider and its triangle: `forward-librhi` (`src/runtime/renderer-forward-librhi.provider.json`; macOS, client; SDK `ENGINE_LIBRHI_GPU_DIR`, set only when librhi has a GPU backend, so a Mac without the Metal compiler lists it as not built, with the reason). `LibrhiRenderer` (`src/render/librhi/`) on librhi's C API, not its C++ wrapper, which needs C++23 (`std::expected`) where the engine is C++20. A device (Auto, never Null), validation errors counted and logged instead of librhi's print-and-abort; a swapchain through librhi_present on the window's CAMetalLayer, or an offscreen target with two frames in flight; cleared to the camera's colour; `shaders/triangle.slang`, wgpu's first shader unchanged, compiled to a metallib as the engine builds (`engine_slang_metallib_header`, `cmake/EmbedFile.cmake`); read back in the `capture` shape (a readback buffer, the completed value polled, then librhi's wait-and-invalidate rule). The CAMetalLayer code moved from `wgpu/wgpu_surface_macos.mm` to `render/metal_layer_macos.mm`, shared by both renderers (OS-02 names it). `librhi_renderer_test`: the capture contract, the clear colour, the triangle the right way up and not mirrored, the next frame in the next capture, sixty frames with no validation error, and the same triangle on wgpu compared: worst channel difference 0. Skipped (77) with no GPU. Removing the draw or the BGRA swap each fails it. Seen: `engine_player` on a forward-librhi project presents every frame through `LibrhiRenderer::frame` and `rhiSwapchainPresent`. Not yet: the upload seam, the passes, UI; the provider's other methods answer as the null renderer does.
- 2026-12-09 found: librhi is still a private repository (the 2026-12-08 decision to make it public has not been carried out), so every CI job has failed at checkout since slice 1 pushed the submodule; nothing of this order is checked off CI's legs until it is public.
- 2026-12-09 slice 3, librhi's shader profile: `assetlib::kProfileMetallib` ("metallib", renderer "librhi"), cookable on macOS only (Apple's Metal compiler), in the host table every machine tests. `.shader` manifests may name `"renderer": "librhi"`; `ShaderCooker::cookLibrhi` compiles each stage to its own metallib (`SlangTarget::Metallib`, warning 39029 off as librhi's manual says) with librhi's `shaders/` on the include path (`ENGINE_LIBRHI_SHADER_DIR`), so `import rhi.bindless` resolves and those modules are declared inputs, re-keying the DDC when edited; cooker version 6. What librhi is shows in what the cook refuses, by name: a global of the shader's own (anything not `rhi_*`, librhi's root constants and heaps: a resource is reached by bindless index) and any vertex input (`readSlangVertexInputNames`, split out of the WGSL reader: librhi has no vertex buffers). No `parameters` or `samplers` on a librhi manifest yet (the materials item). `LibrhiRenderer::useShader` takes a cooked one in place of the triangle and refuses a bgfx or wgpu one by name, and bytes librhi cannot load (counted; the old program keeps drawing). Seen: shaders/triangle.slang cooked for librhi draws exactly as the one compiled with the engine, a full-screen fill covers every corner, a shader through rhi.bindless and rhi.indirect cooks. Each refusal, and `useShader` keeping the old pipeline, removed in turn fails a test. The `rhi_vertexIndex` clause moved to the meshes item, where vertices are first pulled.
- 2026-12-09 slice 4, the upload seam and materials' textures. `librhi_gpu` (`src/render/librhi/`), librhi's backend for gpu.h: the asset path's meshes and textures land on the librhi device while the renderer is up. Vertices are a storage buffer (librhi has no vertex buffers), indices an index buffer, both device-local through a staging buffer; textures through a staging buffer, rows 256 bytes apart and mips 512, RGBA8 and BC1/3/5/7 (librhi has no ASTC or ETC2: those are refused once, by name). librhi's destroys wait for the GPU, so staging is released as soon as its copy is submitted. `open` never takes a seam another renderer's backend holds: the test's wgpu comparison started mid-run had replaced librhi's backend and cleared it at its shutdown, so the comparison now runs after librhi's shutdown. Materials: a librhi `.shader` declares textures as a name and a fallback (at most 8, root constants); each is a slot in order, the cook defines `MATERIAL_<name>=<slot>`, and the engine's `shaders/librhi/material.slang` gives `materialTexture(slot)` and `materialSampler()` over librhi's bindless heap. `LibrhiRenderer::useMaterial` fills the slots with bindless indices by name: the registry's loaded texture (refused if it is not librhi's) or the fallback (`white`, `flatNormal`, refused by name otherwise); `frame()` sets them as root constants with the pipeline. Seen: fallbacks land by name not position, a material's white, a texture uploaded through the seam, a mip chain (mip 0), BC1; a texture the `.shader` does not declare fails the cook naming it; shutdown's close releases what the seam still held. Handing slots out by position, dropping the root constants, or an unaligned staging pitch each fails the test. In the player, the engine's own primitives upload through the librhi seam.
- 2026-12-09 slice 5, meshes (the item stays open for bgfx's leg). A librhi `.shader` lists its `"vertexInputs"` by semantic; the cook records them (the cooked shader's vertexInputs) and defines `MESH_<semantic>` for each, and the engine's `shaders/librhi/mesh.slang` (`librhi.mesh`) has a reader only for those (`meshPosition`, `meshNormal`, ... `meshWeights`), so reading an unlisted one fails the cook naming it. The renderer passes the mesh's vertex buffer as a bindless index (user word 9) and its cooked flags (word 10); the shader works out stride and offsets from the flags, the cooked vertex being interleaved in a fixed attribute order, and reads through `rhi_vertexIndex`. `LibrhiRenderer::useMesh` draws indexed from the seam's buffers, refusing another renderer's, more indices than the buffer holds, or a mesh lacking an attribute the shader lists (by semantic; `useShader` likewise for the current mesh); it looks the buffers up every frame, so a mesh destroyed since is not drawn (no validation error). `useTriangle` goes back to the built-in program. Seen: the mesh cooker's triangle loaded by the runtime's own loader draws coloured by its cooked normal; a 28-byte position-normal-colour mesh reads its colour at byte 24 as unorm8; the same cooked file loaded onto wgpu and drawn by wgpu's lit shader matches librhi's picture, 0 channels past 2/255. Offsets that ignore the flags, or useMesh not checking inputs, each fail the test. Not yet: bgfx drawing that file in the same comparison, so the item's "all three" is two.
