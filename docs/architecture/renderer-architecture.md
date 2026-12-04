---
status: target
verified: 2026-08-01
covers:
  - src/render/
---
# Renderer Architecture (target)

> **This is the design we are building toward, not what exists.** For what the
> renderer *is* today — 9 ranked findings, 3 critical, with measurements — see
> **`docs/plans/renderer-audit-and-plan.md`**. This document supersedes the June 2026
> version of this file, whose migration plan was never executed.

## 1. What this renderer is for

Four requirements, in priority order. Every decision below is traceable to one
of them, and when they conflict the earlier one wins.

1. **Small-to-medium studios ship real games on it.** Good defaults matter more
   than maximum capability: it must look right with nobody touching it.
2. **Art direction is the studio's, not the engine's.** Cel-shaded, stylised,
   or photoreal must all be reachable **without forking the engine**. This is
   the requirement most likely to be lost, because it costs architecture rather
   than features.
3. **The low-end floor is real hardware.** Intel UHD 630, ~128 MB usable VRAM,
   4 GB system RAM. Not a stretch goal — the acceptance test.
4. **Complexity must pay for itself.** One developer maintains this. A
   technique that needs constant care to stay correct is a liability regardless
   of what it renders.

## 2. The decision that shapes everything: clustered forward, not deferred

Deferred shading is the reflex answer for many lights. It is the wrong answer
here, and requirement 3 decides it:

| | deferred | clustered forward |
|---|---|---|
| G-buffer at 1280×720 | ~4 targets ≈ **28 MB**, before shadows | **none** |
| bandwidth per frame | write G-buffer, read it all back | one pass |
| transparency | needs a second forward path anyway | native |
| MSAA | expensive/awkward | works |
| VRAM budget impact | ~25% of the entire 128 MB | ~0 |

On an integrated GPU sharing system memory, **bandwidth is the binding
constraint, not shading math.** A G-buffer spends the scarcest resource first.
Clustered forward keeps one geometry pass, adds a compute/CPU light-binning
step, and scales to hundreds of lights without a fat intermediate.

Today's renderer is *plain* forward with a fixed `MAX_LIGHTS` uniform array —
clustered forward is the natural next step from it, not a rewrite.

**Consequence to accept:** heavy overdraw hurts more than it would in deferred.
Mitigation is a depth prepass (cheap, optional per project) and good culling —
both of which we want anyway.

## 3. Where customization lives — the crux of requirement 2

"Customizable" fails when the extension point is at the wrong granularity.
Today the *only* seam is `IRenderPipeline`: swap it and you inherit nothing —
no culling, no sorting, no light handling. That is a facade, because nobody
reimplements culling to get an outline effect.

Three tiers instead, from most to least used:

| tier | you change | you keep | reaches |
|---|---|---|---|
| **1. Material + shader** | the BRDF, inputs, blend state | everything else | ~90% of art direction |
| **2. Pass graph** | which passes run, in what order | extraction, visibility, submission | outlines, custom post, feature toggles |
| **3. Pipeline replacement** | everything after `RenderWorld` | extraction + visibility | research, exotic pipelines |

**Tier 1 is where cel-shading and photorealism actually differ.** Both need
culling, sorting, batching, shadows, and post — they differ in the shading
function and the post chain. So the material/shader system is the primary
art-direction surface, and it is exactly what does not exist today: `Material`
is a fixed struct of `baseColor/normal/roughness/metallic`, and shaders are
compile-time C arrays baked into the binary (audit R3).

## 5. RenderWorld — the contract

A **frozen, POD description of one frame**. No `flecs::entity`, no registry
lookups, no pointers into game state.

```
RenderWorld {
    Span<RenderItem>  items;      // transform, mesh, material, bounds, flags
    Span<LightItem>   lights;
    Span<CameraItem>  views;      // main, shadow cascades, reflections
    FrameConstants    frame;      // time, exposure, ambient…
}
```

Why it is worth the copy:

- **Extraction parallelises** — items are independent, output is a flat array.
- **Passes cannot cheat.** A pass that can reach the ECS eventually will, and
  then it cannot be reordered or reused. This is the boundary that keeps tier-2
  customization honest.
- **Testable without a GPU.** Culling, LOD and sorting become pure functions
  over PODs — which matters because `src/render` has no GPU test harness and
  is the least-verified subsystem in the engine.
- **Determinism.** Same `RenderWorld` → same draws, so golden-image tests and
  frame replay become possible.

## 10. Deliberately not building (and the trigger that changes it)

- **Deferred / visibility buffer** — trigger: the low-end target stops being a
  requirement. (§2.)
- **Occlusion culling** — trigger: a real scene where frustum culling leaves
  most draws invisible.
- **Virtual textures / streaming megatextures** — trigger: texture working set
  exceeds VRAM after quality tiers. Not close.
- **Real-time GI, ray tracing** — trigger: hardware floor rises well above a
  UHD 630. Baked lighting first; it is what a small studio ships anyway.
- **Mesh shaders / bindless** — trigger: bgfx exposes them portably.
- **Multi-threaded submission** — trigger: submit shows up in the profile
  (today: 0.13 ms).

Each is defensible to revisit *with a measurement*. None is free, and every one
of them costs more maintenance than it looks like it will.

## 11. Migration

Ordered so each step leaves a working renderer and delivers something on its
own. Detail and current status live in `docs/plans/renderer-audit-and-plan.md`.

1. **GPU resource cache** — identity, refcounts, budget. *Done.*
2. **Render tooling** — VRAM census, duplicate report, leak detector. Turns
   `src/render` from untestable into measurable.
3. **Extraction split** — build the real `RenderWorld`; move culling, sorting
   and light packing out of the pipeline. Unlocks tiers 2 and 3 for real.
4. **Render graph** — static node list, declared resources, aliasing.
5. **Material + shader assets** — `ShaderCooker`, data-driven materials,
   pluggable shading model. This is when requirement 2 is actually met.
6. **Scale work** — instancing, LOD, clustered lights, hierarchical culling,
   each behind its trigger in §9.

Steps 1–2 are foundation, 3–4 are architecture, 5 is the product promise, 6 is
performance. Doing 6 before 3 is the classic trap: optimisations wired into a
monolith have to be rewritten when the monolith is split.
