---
status: plan
id: WO-149
title: The wgpu renderer behind `EngRendererProvider` — both parts of `renderer_conformance` passed beside bgfx
program: renderer
priority: P2
size: L
state: parked
depends: [WO-099]
contracts: [renderer-provider]
touches:
  - src/render/wgpu/
  - src/runtime/renderer-forward-wgpu.provider.json
  - tests/renderer_conformance/
  - tests/CMakeLists.txt
source: WO-146's conformance item, split out 2026-12-09 (owner: "split the three into their own orders")
parked-until: a game needs a second renderer (DR-0046)
---
## Why
`tests/renderer_conformance/` checks the renderer contract (`include/eng/eng_renderer.h`) on the C API alone, and only the null renderer implements that contract. bgfx and wgpu are still driven through `IRenderer`, handed the engine's registries. WO-099 puts bgfx behind the table (surfaces, extract and present, assets through `acquire_asset`); WO-145 adds the picture: what a renderer must draw, checked against reference images. A wgpu table built before them would pass the protocol while drawing nothing, which proves nothing, and would guess at what WO-099 settles.

wgpu is the contract's second drawing renderer, and the first with different limits (DR-0039 freezes the contract once three have held it), so what it has to bend is the point.

## Done when
- [ ] a `forward-wgpu` `EngRendererProvider`: surfaces (window, offscreen, several at once, each its size), extract capturing the frame and present drawing it without reading the world, assets acquired from the host for its cook profile and released, the optional parts it can offer (capture, stats)
- [ ] it passes the protocol part of `renderer_conformance` beside bgfx
- [ ] it passes a picture part checked against reference images, written when this order is unparked, beside bgfx
- [ ] what bending the contract took is recorded here (and in DR-0039's log if the contract changed)

## Contract
Nothing: until this lands, a project choosing `forward-wgpu` gets it through `IRenderer` exactly as now; the table is an addition.

## Log
- 2026-12-09 split from WO-146.
