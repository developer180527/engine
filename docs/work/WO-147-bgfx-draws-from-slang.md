---
status: plan
id: WO-147
title: bgfx draws from Slang's output — one shader source for both renderers, `.sc` retired, slangc on every machine that builds bgfx
program: renderer
priority: P2
size: L
state: done
done: 2026-12-09
evidence: render_golden_test (worst 0), renderer_compare_test (0.000% on every scene and UI case), slang_shader_cook_test (cooked standard.shader = built-in bytes), editor_imgui_shaders_test
claimed: 2026-12-09
owner: claude
depends: [WO-146]
touches:
  - cmake/EngineSlang.cmake
  - CMakeLists.txt
  - src/CMakeLists.txt
  - shaders/
  - src/assets/cookers/shader/
  - src/render/shader/
  - src/render/ui/
  - src/editor/imgui/
  - modules/assetlib/
  - tests/cooked_format/
  - .github/workflows/ci.yml
source: WO-146's shaders item, split out 2026-12-09 (owner: "split the three into their own orders")
---
## Why
Every `.sc` shader now has a Slang source (`shaders/standard.slang`, `output.slang`, `lines.slang`), and wgpu draws from it pixel for pixel as bgfx does (`renderer_compare_test`). bgfx still compiles its own `.sc` copies through `shaderc`, so each shader is written twice and the two can drift. WO-146 meant bgfx to take Slang's output once its passes matched on wgpu; they do.

Two things stand in the way. **slangc becomes a build requirement of the default renderer:** today only the wgpu provider needs it (macOS, by `ENGINE_SLANGC`); bgfx builds on Windows, Linux and CI, which have none. That is an owner decision: pin and fetch slangc on every platform (as `cmake/EngineSlang.cmake` does on macOS), or keep `.sc` for bgfx and check the two against each other. **bgfx's binary format:** a bgfx shader is its own container (uniform table, attributes, the backend's code), and its passes set per-draw uniforms; Slang's Metal, SPIR-V or HLSL must be wrapped in that container, and either bgfx's uniforms named the way Slang lays them out, or bgfx's passes moved to storage buffers (G4) as wgpu's are.

## Decision (owner, 2026-12-09)
**slangc is required, fetched.** Configure downloads the pinned slangc (2026.19) for the host from Slang's releases, checks its SHA-256 and caches it per user (`cmake/EngineSlang.cmake`; `-DENGINE_SLANGC=<path>` names another, the wrong version is an error). CI does the same into a cached directory (`ENGINE_TOOLS_CACHE`). `.sc` is not kept: one source, no check of two.

## Done when
- [x] the owner's decision recorded here: slangc required wherever bgfx builds (and how it is fetched and pinned per platform), or `.sc` kept with a check that the two agree
- [x] if slangc: bgfx's programs built from the Slang sources for each bgfx backend the engine ships (Metal, D3D, Vulkan), the `.sc` files removed, and CI builds them
- [x] `render_golden_test` matches its goldens and `renderer_compare_test` still finds no difference
- [x] what bgfx needed bent (its container, its uniforms, G4) recorded here

## What bgfx needed bent
- **Its container.** bgfx reads only its own (v14: hashes, uniform table, code, attributes); its `shaderc` was the only writer. `bgfx_container` writes it from Slang's SPIR-V (mirrored from bgfx's sources, which are not editable): the uniform table from spirv-cross's reflection, Metal by spirv-cross's MSL as shaderc makes it, DXBC from slangc wrapped as is. The built-in programs (`tools/slang_bgfx`) and the cooker use the same code and the same slangc flags; `slang_shader_cook_test` holds the cooked `standard.shader` to the built-in bytes. bgfx's shader tools are no longer built (only `ENGINE_EXPERIMENT_LIBGUI`'s sandbox still uses `.sc`).
- **SPIR-V by way of GLSL.** Slang's direct SPIR-V wraps an indexed uniform array in a struct (`_Array_*`), which bgfx's table cannot name. The GLSL route keeps `float4[N]`, at the cost of a `_<n>` suffix on every name, which the container strips (so a source's own names never end in `_<digits>`); vertex inputs are matched to bgfx's attributes by name suffix.
- **Its uniforms, by name and layout.** bgfx's predefined matrices are declared as four `float4` columns (`u_viewProj[4]`, `u_model[4]`), which is what bgfx uploads and what surface.slang's `apply` reads, so both renderers share the transform code; `u_shadowMtx` stays a `float4x4` (Mat4). Matrix layout is pinned column-major. The bone palette's float4s are each bone's COLUMNS (`skin.slang`), which the `.sc` code had written as a row-vector multiply.
- **The varyings hash.** bgfx links a program only when the vertex stage's output hash equals the fragment stage's input hash; both are computed from the SPIR-V interface (location, size), and the cooker refuses a pair that disagrees.
- **G4 not needed.** bgfx keeps its per-draw uniforms; nothing moved to storage buffers. The wgpu port's storage-buffer layout and bgfx's uniforms share the shading code (surface.slang's `IScene`), not the binding model.
- **Profiles.** The cooked format (cshader v5) has `metal`, `spirv`, `dxbc`, `wgsl`; OpenGL is gone, and D3D11 and D3D12 both take `dxbc`, cooked only on a Windows host.
- **Also moved to Slang:** libgui's bgfx port (`ui/shaders/libgui_ui.slang`, shared with wgpu) and the editor's ImGui (`editor/imgui/shaders/`).

## Log
- 2026-12-09 split from WO-146.
- 2026-12-09 done: every bgfx program built from Slang; `.sc`, shaderc and the GL profile removed; render_golden worst 0, renderer_compare 0.000% on every scene and UI case; the editor checked on screen. Vulkan and DXBC are checked by CI's Linux and Windows legs, not on this Mac.
