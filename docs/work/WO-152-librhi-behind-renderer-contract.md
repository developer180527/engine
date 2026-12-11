---
status: plan
id: WO-152
title: The librhi renderer behind `EngRendererProvider` — both parts of `renderer_conformance` passed beside bgfx and wgpu
program: renderer
priority: P2
size: L
state: parked
depends: [WO-099]
contracts: [renderer-provider]
touches:
  - src/render/librhi/
  - src/runtime/renderer-forward-librhi.provider.json
  - tests/renderer_conformance/
  - tests/CMakeLists.txt
source: WO-090's conformance item, split out 2026-12-09 (owner: "split them out and close WO-090")
parked-until: a game needs a second renderer (DR-0046)
---
## Why
`tests/renderer_conformance/` checks the renderer contract (`include/eng/eng_renderer.h`) on the C API alone, and only the null renderer implements it; librhi, like bgfx and wgpu, is driven through `IRenderer`, handed the engine's registries. WO-099 puts bgfx behind the table, with goldens for the picture, so a librhi table before it would guess at what WO-099 settles (WO-149 says the same for wgpu).

librhi would be a renderer with different constraints from WebGPU's (bindless, no vertex buffers, no bind groups), so what it has to bend is the point (Godot's RenderingDevice, built against Vulkan alone, bent for D3D12 and Metal; research 2026-12-08).

## Done when
- [ ] a `forward-librhi` `EngRendererProvider`: surfaces (window, offscreen, several at once), extract capturing the frame and present drawing it without reading the world, assets acquired from the host for its cook profile (metallib) and released, the optional parts it can offer (capture, stats)
- [ ] it passes the protocol part of `renderer_conformance` beside bgfx and wgpu
- [ ] it passes a picture part checked against reference images, written when this order is unparked, beside bgfx and wgpu
- [ ] what bending the contract took is recorded here (and in DR-0039's log if the contract changed)

## Contract
Nothing: until this lands, a project choosing `forward-librhi` gets it through `IRenderer` exactly as now; the table is an addition.

## Log
- 2026-12-09 split from WO-090.
- 2026-12-11 parked, its renderer off by default (DR-0046). `.github/workflows/renderers.yml` builds the tree with it on, weekly on macOS, build only; that leg needs the `LIBRHI_TOKEN` secret and fails by name without it.
