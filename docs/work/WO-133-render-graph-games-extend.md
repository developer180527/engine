---
status: plan
id: WO-133
title: The render graph, and a public pass API — a kit adds or replaces a pass on any renderer that has the graph
program: renderer
priority: P2
size: L
state: todo
depends: [WO-146, WO-099]
touches:
  - include/eng/eng_renderer.h
  - src/render/pipeline/
  - tests/renderer_conformance/
source: owner 2026-12-08 ("no pre-built render graph scripts could add or customise")
---
## Why
A game cannot change how a frame is drawn. `IRenderPipeline` is internal, C++ only and shaped by bgfx; `drawSubmit` adds meshes to the existing passes and nothing else. Passes are hand-ordered views, and every target lives the whole frame, so the shadow map (16 MB), scene depth (9 MB) and HDR target (18 MB) never share memory. Engines games ship on expose a graph to engine-level code (Unreal's RDG and scene view extensions in C++; Unity's render graph and renderer features in C#) and only parameters to gameplay scripts. This order does the same, on the renderer contract, so a swap keeps the game's passes.

## Done when
- [ ] **Inside the renderer:** shadow, opaque and post are graph passes that declare what they read and write; barriers and order come from those declarations
- [ ] **Transient memory:** targets used within one frame share memory where their lifetimes allow; the Last Rotor's peak GPU memory measured before and after, in this log
- [ ] **Public API** (`eng_render_graph.h`, C): a kit registers a pass by name, placed before or after a named pass, as a fullscreen, draw-list or compute pass; resources by name, sized relative to the view, read or written; shaders as cooked Slang (WO-090), never a GPU handle
- [ ] **Replace, not only add:** a kit can stand in for a named pass (its own tonemap, say), and the renderer refuses a graph with a cycle or an unwritten read, at load, with the pass named
- [ ] **Lua:** turns passes on and off and sets their parameters; it writes no shaders
- [ ] **Swap proof:** one sample kit pass (fog or an outline) draws the same pixels on bgfx and on librhi, as reference images, and both pass `renderer_conformance` with it
- [ ] A renderer without the graph says so with a capability bit; a project that needs it is refused at boot (WO-134)

## Not in scope
GPU-driven culling, ray tracing and mesh shaders (G6–G8, their own orders). The WebGPU renderer. Graphs authored in the editor.
