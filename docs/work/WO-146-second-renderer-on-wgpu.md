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
  - tests/renderer_compare_test.cpp
  - tests/wgpu_submit_bench.cpp
  - tests/render_scenes.h
  - tests/render_golden_test.cpp
  - src/render/forward_pipeline.h
  - src/render/submit_stats.h
  - src/assets/cookers/shader/
  - src/assets/cookers/material/
  - cmake/EngineSlang.cmake
  - cmake/slang_embed.cmake
  - shaders/
  - modules/assetlib/include/assetlib/shader_asset.h
  - modules/assetlib/src/formats/shader_asset.cpp
  - src/render/shader/shader_select.cpp
  - src/render/shader/shader_library.cpp
  - src/render/shader/info.md
  - src/render/material.h
  - src/runtime/services/asset_service.cpp
  - modules/assetlib/include/assetlib/material_asset.h
  - modules/assetlib/src/formats/material_asset.cpp
  - tests/material_cooker_test.cpp
  - tests/slang_shader_cook_test.cpp
  - tests/shader_cooker_test.cpp
  - tests/shader_select_test.cpp
  - tests/package_closure_test.cpp
  - tests/render_pipeline_test.cpp
  - tests/cooked_format/
  - modules/assetlib/include/assetlib/mesh_asset.h
  - modules/assetlib/src/formats/mesh_asset.cpp
  - src/render/gpu.h
  - src/render/gpu.cpp
  - src/render/gpu_bgfx.h
  - src/render/gpu_bgfx.cpp
  - src/render/gpu_backend.h
  - src/render/cooked_texture.h
  - src/render/renderer/device.cpp
  - tests/gpu_test_device.h
  - docs/contracts/gpu-seam.md
  - src/render/vertex.h
  - src/render/skinned_vertex.h
  - src/render/primitive_library.h
  - src/assets/loaders/mesh_loader.cpp
  - src/runtime/services/async_loader.h
  - src/runtime/services/async_loader/parse.cpp
  - src/runtime/services/async_loader/upload.cpp
  - tests/gpu_seam_test.cpp
  - tests/fuzz_mesh_loader_test.cpp
  - tests/mesh_ownership_test.cpp
  - tests/texture_ownership_test.cpp
  - tests/asset_cook_request_test.cpp
  - docs/work/WO-138-runtime-meshes-and-colliders.md
  - src/render/scene_extractor.h
  - src/render/scene_extractor.cpp
  - src/render/submesh_expand.h
  - src/render/renderer.h
  - src/render/renderer.cpp
  - src/render/renderer/targets.cpp
  - src/render/pipeline/
  - src/render/world/
source: owner 2026-12-08 ("the first renderer is bgfx, the second wgpu, the third librhi"); WO-090 (its plan, which this order takes over as the second renderer); wgpu-native v29.0.1.1 (gfx-rs/wgpu-native, webgpu.h)
---
## Why
The engine has one renderer, and everything around it is shaped by bgfx: shaders are bgfx `.sc` cooked by `shaderc`, materials name texture slots, meshes carry bgfx's vertex layout, the editor's UI draws through bgfx, and the pipeline stops at 4 096 draws because per-draw uniforms fill Metal's fixed 8 MB scratch (`ForwardPipeline::kMaxDrawsPerFrame`). Generalising the engine with no second renderer is guessing at abstractions.

The owner set the order on 2026-12-08: bgfx first, wgpu second, librhi third (WO-090). wgpu is the second because one implementation reaches every target the engine wants (Metal, Vulkan, D3D12, and through WebGPU the browser), iOS and Android included (WO-132), and because WebGPU's limits are a different set of constraints from bgfx's, which is what proves the seam. Its limits are its cost: no bindless tables, no ray tracing, no mesh shaders; those stay librhi's (WO-090).

wgpu is Rust; the engine uses wgpu-native's C API (`webgpu.h`, `wgpu.h`), built from source by cargo the way libgui is (`cmake/EngineLibgui.cmake`), pinned as a submodule and moved on purpose.

## Done when
- [x] wgpu-native pinned as the submodule `third_party/wgpu-native` at one tag, built from source by cargo into the build directory (`--locked`, never into the submodule), behind `ENGINE_WITH_WGPU`; the tag and `wgpuGetVersion()` checked by a test
- [x] a `forward-wgpu` provider (manifest, macOS first) chosen in `project.json` beside `forward-bgfx`, that presents into the engine's window through a wgpu surface, clears it to the camera's colour and draws one triangle; with no window it draws into a texture of its own; `readPixels` gives the capture shape; refused by name where it is not built (WO-086)
- [ ] shaders: one Slang source per current shader, cooked per renderer (bgfx `.sc` for bgfx, WGSL for wgpu) through the shader cooker and DDC; the cooked shader names its renderer, so a mismatched one is refused at load by name (G3). The cook, the renderer's name and the refusal are done (slice 2); every `.sc` shader has its Slang source (slice 7: `standard.slang` for the lit, instanced, skinned and shadow programs, `output.slang`, `lines.slang`) and the passes match (`renderer_compare_test`). Left: bgfx taking Slang's output, which puts slangc on every machine that builds bgfx, CI's included (an owner decision; see the log)
- [x] materials name their textures; which slot or binding each lands in is the renderer's choice. The bgfx renderer binds them as before (uniform and stage); the `.cmat` gained the names (version 4), so materials cook once more
- [x] meshes: the cook defines the vertex format, and both renderers draw the same mesh from the same cooked file. The format is the cooked mesh's vertex flags; bgfx builds its layout from them (the same layouts as before, by bgfx's own hash) and wgpu from them and the shader's cooked vertex inputs. The two drawing one scene side by side is the comparison item's
- [x] the forward pipeline ported pass by pass (shadow, opaque, output): per-draw data in a storage buffer indexed by instance, no per-draw uniforms (G4)
- [x] the two renderers compared on the same scene: the images match within a stated tolerance (a readback test), and the submit counters and GPU time are recorded side by side
- [x] the 4 096-draw ceiling gone from the wgpu renderer, shown by a scene of 20 000 unbatched draws, measured with `render_submit_bench`'s method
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
- 2026-12-09 slice 2, shaders: slangc 2026.19 (DR-0013's pin), the release for macOS arm64 (59 MB, sha256 checked against the release's digest), unpacked under `~/Library/Caches/engine-tools/`, found and version-checked by `cmake/EngineSlang.cmake` (`ENGINE_SLANGC`; another version is treated as absent); the wgpu provider lists it as an SDK. The renderer's triangle is now `shaders/triangle.slang`, compiled to WGSL as the engine builds and embedded (`engine_slang_wgsl_header`); the hand-written WGSL is gone. The shader cooker takes a `.shader` naming `"slang"` and cooks it to the new `wgsl` profile, one compile per stage and feature combination (`slangc_invoke`, out of process, warnings as errors), keyed on slangc's version, `import`ed modules declared. `.cshader` version 2 names its renderer ("bgfx" for `.sc`, "wgpu" for Slang) and its entry points; a file whose variants are another renderer's does not load (C++ and the Rust reader in `tests/cooked_format`). `WgpuRenderer::useShader` draws with a cooked shader and refuses a bgfx one by name; bgfx's `selectVariant` refuses a wgpu one by name and its `ShaderLibrary` indexes only bgfx's, so a wgpu shader of the same name never shadows one; WGSL wgpu rejects is refused and the previous program kept (wgpu returns a pipeline anyway and reports the error, which is counted). Tests: `slang_shader_cook_test` (registered only where slangc is, so it never skips), `wgpu_renderer_test` draws the cooked triangle and a cooked full-screen fill whose colour proves the cooked shader drew; mutation-checked (no renderer check either side, rejected WGSL kept, defines dropped, mixed renderers loading, slangc's version unkeyed: each fails). Seen in a window: `engine_player` on a `forward-wgpu` project draws the Slang triangle. A Slang `.shader` may not declare parameters or samplers yet (refused): they were checked against bgfx's uniform tables, and the wgpu renderer's materials bring their own. Not yet: CI has no slangc, so there the wgpu renderer and these tests are not built.
- 2026-12-09 slice 3, materials name their textures: a Slang `.shader` declares its textures as a name and a fallback (bgfx's `uniform` and `stage` refused). Each slangc run also writes Slang's reflection (`slang_reflect`); the `.cshader` (version 3) carries every global texture and sampler as a binding (name, group, binding, kind). The cook fails when a declared texture is not a `Texture2D` the shader has, when a feature would add, remove or move a binding, or when a resource is outside space 0. The `.cmat` (version 4) names each texture (the shader's sampler name; a nameless one does not load), and so does the runtime's `Material::TextureBind`; bgfx still binds by uniform and stage. `WgpuRenderer` lays out its bind group from the cooked shader's bindings (an explicit pipeline layout, so one group serves both stages) and `useMaterial` fills it by name: the material's texture of that name, else the fallback, from its own 1×1 white and flat-normal textures and one linear sampler. Refused by name: a material naming a loaded texture (the engine's textures are bgfx's until the meshes item), an unknown fallback, a shader binding a texture it did not declare (an engine resource such as a shadow map; none is provided yet). `material.h` is declared shared in the wgpu manifest: it is the runtime's material type every renderer is handed. Tests: `slang_shader_cook_test` (bindings read, a declared texture binds where the shader put it, a missing one and a moving one fail), `wgpu_renderer_test` (with no material and with one, the picture shows which texture reached `baseColor`, listed so that position or last-wins would draw the wrong one), `material_cooker_test` (names resolved and round-tripped); eight mutations each fail a test (one survived the first draft, the test reordered so it cannot). Parameters on a Slang shader are still refused: their layout is the opaque pass's storage buffer (G4).
- 2026-12-09 slice 4, meshes: the cooked mesh's vertex flags ARE the vertex format. The attribute table (order, size, components, type, Slang/HLSL semantic) moved into `mesh_asset.h` as `kVertexAttributes`, and `loadMesh` refuses flags that name no position, set unknown bits, or disagree with the stride. `gpu::VertexFormat` (Standard or Skinned) is gone: `createVertexBuffer` takes the flags, and bgfx's layout is built from them in `gpu.cpp`, once per flag set; `Vertex` and `SkinnedVertex` name their flags (`kVertexFlags`), their size `static_assert`ed against the flags' stride. Every upload passes the cooked file's flags, and the runtime's two-format check reads flags, not stride. The Slang cook records the vertex inputs (`.cshader` version 4: attribute and WGSL `@location`): each input's semantic from Slang's reflection, its location from the WGSL slangc wrote, because 2026.19's reflected varying indices disagree with the WGSL for a struct input beside a loose one (seen: normal reflected at 3, written at 0). An input with no cooked attribute, a duplicate, or one a feature adds is refused by name. `WgpuRenderer::useMesh` uploads a cooked mesh and draws it indexed; its pipeline's vertex layout is the mesh's flags (offsets and stride from the table) read at the shader's locations, remade when a mesh of another layout comes. A shader reading an attribute the mesh lacks, either order, is refused by the semantic. Tests: `gpu_seam_test` (the flags give bgfx exactly the hand-written standard and skinned layouts, by `m_hash`: the first draft read the 8-bit joint indices as integers, which the skinning shaders' `* 255.0` would have broken, and this check fails on it), `wgpu_renderer_test` (a triangle the mesh cooker cooks from an .obj, read back from its `.cmesh`, coloured by the normal the file carries; a 28-byte position-normal-colour mesh whose colour sits where the engine's own vertex has its tangent; the refusals), `slang_shader_cook_test` (the mixed case at the WGSL's locations, an unknown semantic, a feature adding an input, a loader refusing bad inputs), `fuzz_mesh_loader_test` (a vertex-flags corruption and the invariant that an accepted mesh's flags describe its stride); `render_golden_test` matches its goldens. Nine mutations each fail a test (the loader's stride-against-flags check survived until the fuzz case was added). Not yet: the engine's textures on wgpu (still refused by name) and its meshes through the runtime's registries: `useMesh` takes a cooked file, as `useShader` does, until the opaque pass draws the scene.
- 2026-12-09 slice 5, the upload seam serves the running renderer: before the forward passes can draw the scene on wgpu, the scene's meshes and textures must be wgpu's, and `gpu.h` was bgfx's by link. Now `gpu.cpp` dispatches to the backend the running renderer installs at init and removes at shutdown (`render/gpu_backend.h`, a table of functions; `gpu::install`, `gpu::installedBackend`), and names no graphics API. bgfx's implementation moved to `gpu_bgfx.cpp` as a backend (installed by `Renderer`'s device and by `gpu_test_device.h`); `gpu_null.cpp` is gone: with nothing installed `gpu.cpp` is the headless seam, and the server build links it alone. `textureSizeMatches` is computed from assetlib's block geometry, the same for every backend (checked against bgfx's `calcTextureSize`: 176 format, size and mip cases agree). wgpu's backend (`render/wgpu/wgpu_gpu.cpp`): heap blobs, vertex and index buffers and 2D textures in pools under the seam's 16-bit handles, every mip written from its cooked offset, sRGB views where the format has one, BC/ETC2/ASTC as the device has the feature (the device now asks for every compression the adapter has; the M4 has BC). One device owns the seam at a time; a second wgpu renderer (a test's) gets none, and its coming and going leaves the first one's open. `useMesh` takes the seam's handles (what the runtime's loaders make), refusing a destroyed or another renderer's, and a draw of more indices than the buffer holds; `useMaterial` binds a loaded texture from the texture registry. Tests: `wgpu_renderer_test` (the cooked triangle loaded by `MeshBinaryLoader` into the asset registry and drawn from it; an RGBA8 and a BC1 texture uploaded through `gpu.h`, registered, named by a material and drawn; a texture the registry dropped refused; shutdown closes the seam and releases what the registries still held, counted), `gpu_seam_test` (the size check against bgfx). Unit lane 276/276, `render_golden_test` matches. Eight mutations each fail a test (`close` skipping releases survived until it counted them). Seen: `engine_player` on a forward-wgpu project, 120 frames, its scene's cube uploaded through wgpu's backend, exit 0. Next: the opaque pass, drawing the world's submitted draws with per-draw data in a storage buffer.
- 2026-12-09 slice 6, the opaque and output passes draw the world on wgpu. Extraction (the ECS world to a `RenderView`: items, cull streams, lights, LOD, the retained table, submitted draws) moved out of bgfx's `Renderer` into `SceneExtractor` (`render/scene_extractor.{h,cpp}`, history kept from `renderer/extract.cpp`), which each renderer owns; submesh expansion moved from bgfx's opaque pass to `render/submesh_expand.h`. bgfx's renderer forwards to both, unchanged in behaviour (unit lane, `render_golden_test`). `wgpufwd::ForwardPass` (`render/wgpu/wgpu_forward.{h,cpp}`): the shared cull, sort and expansion; per-draw data (model matrix as columns, material index) in ONE storage buffer read by `instance_index`, so a run of equal mesh, material and range is one draw whose `firstInstance` is its first entry, and no draw sets a uniform (G4); material parameters a storage buffer, textures one bind group per material kept while its views stay; the packed lights in one uniform buffer; pipelines per vertex flags and sidedness (an input the mesh lacks reads a stride-0 defaults buffer); depth Less, back faces culled, counter-clockwise front, as bgfx. Drawn into RGBA16F with depth, then the output pass: exposure, PBR Neutral, sRGB. The standard shader ported to Slang (`shaders/standard.slang`, the same BRDF as `fs_triangle.sc`, no shadow yet) and the output (`shaders/output.slang`, no LUT or HDR surface yet: reported once). A still frame (draw-on-change) does no GPU work and leaves the picture, as bgfx's back buffer is left. `useTriangle`/`useShader`/`useMesh` now switch to drawing one program in place of the scene (tests); a game frame no longer has the triangle. Skipped, counted, reported once: skinned items, a mesh whose buffers are not this device's; a material's own shader draws with the standard one. Tests: `wgpu_renderer_test` (an empty world and an ambient-lit cube against `core/output_transform.h`'s reference, to 2/255; two materials lit; a loaded texture through a material; nine cubes one draw of nine instances, each where its entity is; one behind the camera culled; depth; a submitted draw counted and reset; a destroyed mesh skipped with no wgpu error). Twelve mutations each fail a test (front-face culling, a dropped light count and the depth test survived until the lit and depth checks were added). Seen: `engine_player` on a forward-wgpu project draws its lit cube. **Found and fixed (bgfx, BUG-0276):** the same project on forward-bgfx lit a rotated cube as if its normals were turned by the transposed matrix; `vs_triangle.sc`, `vs_instanced.sc` and `vs_skinned.sc` read `model[k].xyz`, a row outside GLSL. Both renderers now draw the same picture. Next: the shadow pass.
- 2026-12-09 slice 7, shadow, skinning, output, lines, timing; the two renderers compared. **Shadow:** the caster and its box moved out of bgfx's shadow pass into `render/world/shadow_setup.h` (one directional caster, the same ortho box and bias; the crop by each device's depth range and origin), which both use; wgpu renders casters into a 32-bit depth map (made only once a light casts, logged with its size; `setShadowResolution`) with its own runs, and the lit shader takes 3×3 PCF by `textureLoad`. **Skinning:** linear blend in `vsSkinned`/`vsShadowSkinned`, bones in a storage buffer gathered per range by bgfx's `skin::gatherBones`, a joint clamped to the draw's bone count; one draw per item and range, as bgfx. **Output:** the grade LUT (a 3D RGBA16F texture, sampled at texel centres), extended-linear output on an RGBA16Float surface where the surface offers it (`requestHdrBackbuffer`; `readPixels` then refuses). **Debug lines:** `lines.slang`, depth-tested, not written, the shared 512k-vertex cap (`render::kMaxDebugLineVertices`, moved from bgfx's pipeline). **GPU time:** timestamp queries where the adapter has them, from the first pass's start to the output pass's start: Metal sampled an end-of-pass write a frame late and an empty pass after the output not at all, so the output's one triangle is outside it. **Compared:** `renderer_compare_test` draws the golden test's four scenes (moved to `tests/render_scenes.h`), a rotated cube and two skinned quads on bgfx, then on wgpu, offscreen at 256², and reads both back. Tolerance: a pixel is wrong past 6/255 in a channel, a scene fails past 1% wrong. Measured: 0 pixels differ in every scene, worst channel 0; draws, shadow draws and items equal in each. GPU time (Release, M4 Pro), bgfx's whole frame against wgpu's shadow and opaque passes: 0.09–0.18 ms against 0.03–0.09 ms. **20 000 draws:** `wgpu_submit_bench` (`render_submit_bench`'s method: each item its own mesh, medians of 31 frames, Release): 20 000 unbatched items are 20 000 draws at 1, 64 and 1 024 materials, record 1.6 ms, submit 7.4–11.6 ms, GPU 1.0 ms; at 4 000, wgpu records in 0.25–0.55 ms and submits in 1.1–1.5 ms, where bgfx's recording alone (Noop) is 0.27–0.43 ms. wgpu-native's encoding of 20 000 draws is now the frame's largest cost, the next thing to cut. ctest runs `wgpu_submit_bench --check` (`wgpu_20k_draws`). Mutation-checked: no shadow term, no LUT, no lines each fail `wgpu_renderer_test`; the shadow pass's bones not uploaded survived it (one skinned item reads offset 0 either way) until the compared scene had two skinned quads, and then fails there. Left, not this order's to finish alone: bgfx taking Slang's output needs slangc wherever bgfx builds, CI's included (CI has none; an owner decision); the editor's UI through either renderer is WO-100's (which waits on WO-099 and WO-105); conformance is the protocol of `EngRendererProvider`, which no drawing renderer implements yet (bgfx's is WO-099; a wgpu table that drew nothing would prove nothing), and the picture is WO-145's.
