---
status: plan
id: WO-134
title: A project names the renderer features it needs; a renderer without one is refused at boot, and every optional feature has a written fallback
program: providers
priority: P2
size: M
state: todo
depends: [WO-099]
touches:
  - include/eng/eng_renderer.h
  - src/project/
  - docs/contracts/renderer-provider.md
  - tests/renderer_conformance/
source: owner 2026-12-08 ("a new provider could stop already working API calls")
---
## Why
Renderers differ: one has ray tracing or the render graph, another (WebGPU, the null one) does not. Capability bits exist (`CAP_EDITOR`, `CAP_HDR_OUTPUT`, `CAP_DEBUG_DRAW`), but nothing stops a game that depends on a feature from starting on a renderer without it, and nothing says what an optional feature does when absent. A swap must never break a working game silently: it is refused before the game runs, or the feature's documented fallback runs.

## Done when
- [ ] **Required:** `project.json` lists the renderer features a target needs; the engine and `engine_build` refuse a renderer that lacks one, naming the feature and the renderer, before any scene loads
- [ ] **Fallbacks:** each optional capability's behaviour when absent is written in `renderer-provider.md` (shadow map for ray-traced shadows, say) and checked by `renderer_conformance`
- [ ] **A feature matrix as data:** each renderer publishes its capabilities in a form tools read (its manifest), and the docs' table is generated from it; one content set, several renderers, as Godot 4's Forward+, Mobile and Compatibility are, never Unity's render pipelines whose swap broke every material (research 2026-12-08)
- [ ] **Extensions:** a renderer's own features are named groups, `engRendererExtension("librhi.raytracing.v1")`, NULL when absent, so code that uses one is visibly tied to it
- [ ] **Scripts:** C and Lua ask `has(feature)`; an absent feature's calls return `ENG_ERROR_UNSUPPORTED`, never crash and never do nothing quietly
- [ ] **Contract versions:** adding a capability or group is a minor version; removing or changing one is a major version, refused by a game built for the old one
- [ ] **Proof:** a test project that requires a capability the null renderer lacks is refused at boot on it and runs on bgfx

## Not in scope
Two renderers at once (DR-0039: one per target in v1).
