---
status: plan
id: WO-147
title: bgfx draws from Slang's output — one shader source for both renderers, `.sc` retired, slangc on every machine that builds bgfx
program: renderer
priority: P2
size: L
state: todo
depends: [WO-146]
touches:
  - cmake/EngineSlang.cmake
  - src/CMakeLists.txt
  - shaders/
  - src/assets/cookers/shader/
  - src/render/shader/
  - .github/workflows/ci.yml
source: WO-146's shaders item, split out 2026-12-09 (owner: "split the three into their own orders")
---
## Why
Every `.sc` shader now has a Slang source (`shaders/standard.slang`, `output.slang`, `lines.slang`), and wgpu draws from it pixel for pixel as bgfx does (`renderer_compare_test`). bgfx still compiles its own `.sc` copies through `shaderc`, so each shader is written twice and the two can drift. WO-146 meant bgfx to take Slang's output once its passes matched on wgpu; they do.

Two things stand in the way. **slangc becomes a build requirement of the default renderer:** today only the wgpu provider needs it (macOS, by `ENGINE_SLANGC`); bgfx builds on Windows, Linux and CI, which have none. That is an owner decision: pin and fetch slangc on every platform (as `cmake/EngineSlang.cmake` does on macOS), or keep `.sc` for bgfx and check the two against each other. **bgfx's binary format:** a bgfx shader is its own container (uniform table, attributes, the backend's code), and its passes set per-draw uniforms; Slang's Metal, SPIR-V or HLSL must be wrapped in that container, and either bgfx's uniforms named the way Slang lays them out, or bgfx's passes moved to storage buffers (G4) as wgpu's are.

## Done when
- [ ] the owner's decision recorded here: slangc required wherever bgfx builds (and how it is fetched and pinned per platform), or `.sc` kept with a check that the two agree
- [ ] if slangc: bgfx's programs built from the Slang sources for each bgfx backend the engine ships (Metal, D3D, Vulkan), the `.sc` files removed, and CI builds them
- [ ] `render_golden_test` matches its goldens and `renderer_compare_test` still finds no difference
- [ ] what bgfx needed bent (its container, its uniforms, G4) recorded here

## Log
- 2026-12-09 split from WO-146.
