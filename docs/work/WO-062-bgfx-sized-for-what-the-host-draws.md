---
status: plan
id: WO-062
title: bgfx is sized for what the host draws, not for its defaults (about 49 MB down to about 21 MB)
program: renderer
priority: P1
size: S
state: done
done: 2026-12-02
evidence: tests/device_heap_budget_test.cpp (an empty game in a real hidden window, bgfx's peak heap 4.24 MB against a 5.86 MB budget; bgfx's defaults put back read 19.63 MB and fail it); tests/render_pipeline_test.cpp testDebugLineCeiling (drop, count and once-per-frame report; red with the ceiling removed); engine_host and editor on an empty project before/after, and the 50k stress scene unchanged (log below)
depends: []
touches:
  - src/render/renderer/device.cpp
  - src/render/device_heap.h
  - src/render/renderer.h
  - src/render/renderer.cpp
  - src/render/renderer_interface.h
  - src/render/renderer_null.h
  - src/render/render_context.h
  - src/render/submit_stats.h
  - src/render/forward_pipeline.h
  - src/render/pipeline/opaque_pass.cpp
  - src/runtime/runtime.h
  - src/runtime/runtime_boot.cpp
  - src/editor/main.cpp
  - src/editor/imgui/imgui_bgfx.cpp
  - CMakeLists.txt
  - tests/device_heap_budget_test.cpp
  - tests/render_pipeline_test.cpp
  - tests/CMakeLists.txt
  - docs/work/WO-050-empty-game-costs-nothing.md
source: review 2026-10-07, items 2 and 3 (every bgfx allocation over 256 KB, logged under the debugger)
---
## Why
An empty project holds 49 MB in bgfx, and about 30 MB of it is two `bgfx::init` settings nobody set.

WO-050 left the bgfx heap at 49 MB without asking which of it can be sized at run time. Most of it can:

| what | size | sized by |
|---|---|---|
| uniform buffers, 8 encoders × 2 frames × 1 MB | 16 MB | `init.limits.maxEncoders`. The engine renders on one thread (DR-0008) and ImGui uses one encoder, so 1 does. Saves 14 MB |
| transient vertex and index buffers | 16 MB | `init.limits.transientVbSize`, `transientIbSize`. The player uses them for debug lines and one 3-vertex triangle; the editor's ImGui needs more. Saves about 14 MB in the player |
| per-frame tables for 16 383 draws | 14.5 MB | compile time (`BGFX_CONFIG_MAX_DRAW_CALLS`). The pipeline caps at 4 096 draws |
| Metal context, uniform cache | 2 MB | fixed |

The draw tables also cost time: every frame, even an empty one, clears and sorts arrays sized for 16 383 draws.

## Done when
- [x] `maxEncoders = 1` in every host, with a comment citing DR-0008
- [x] transient buffer sizes set per host: the player and the server small (sizes measured from the real users, with headroom written down), the editor at what ImGui needs
- [x] **running out is handled, never a crash**: every transient allocation checks what is available first (`getAvailTransientVertexBuffer`/`IndexBuffer`), drops what does not fit, and reports it once per frame like the external-draw ceiling does. A test that draws more debug lines than fit shows the drop and the report
- [x] `BGFX_CONFIG_MAX_DRAW_CALLS` lowered to the pipeline's 4 096 cap **if** the 50k scene is unchanged (draws, shadow draws, extraction time, GPU time), measured before and after. If it is not, the reason goes in the log and the value stays
- [x] measured after: the bgfx heap for an empty player project and for the editor, and the per-frame cost of an empty frame
- [x] the windowed budget check (WO-061's gate, or its own if that lands later) fails when the player's bgfx heap exceeds the measured figure plus a written margin. Restoring the defaults turns it red, checked
- [x] WO-050's log corrected: the remaining bgfx heap was mostly sizeable at run time

## Contract
Nothing: a host that sets no sizes gets bgfx's defaults, as today. Out of transient space, a draw is dropped and reported, never asserted on.

## Not in scope
Memory that grows with content: that is the custom RHI's job (DR-0012). This order only stops reserving for content an empty game does not have.

## Log
- 2026-12-02 — **Closed. The bgfx update had already moved the numbers.** This
  order was written against the bgfx before WO-101. The one after it reserves
  draw storage dynamically (1 024 draws, growing on demand, with
  `BGFX_CONFIG_MAX_DRAW_CALLS` only the ceiling), starts uniform buffers at
  128 KB, and grows the transient pools in chunks that shrink again after 60
  quiet frames, but never below `minTransientVbSize`/`minTransientIbSize`. So
  an empty project held 19.75 MB in bgfx, not 49, and 16 MB of that was the
  transient floor (6 MB vertex + 2 MB index, for the submit and the render
  frame), which an empty game never touches. Every bgfx allocation of 256 KB or
  more, logged: 2 x 6 MB, 2 x 2 MB, 2 x 768 KB, 2 x 256 KB, 1 x 345 KB.
  - **What the hosts actually use**, the peak of bgfx's `transientVbUsed` /
    `transientIbUsed` over 300 frames: empty project 0 / 0; fps_shooter 636 B
    / 0; the 50k stress scene (shadows on) 1.19 MB / 0, all instance data; the
    editor on an empty project 64 KB / 12 KB (ImGui).
  - **Sized from that.** `maxEncoders = 1` (DR-0008: one thread submits; ImGui
    begins its encoder on it). The transient floor is a host setting,
    `EngineConfig::transientVbReserve/IbReserve` and
    `IRenderer::setTransientReserve`, applied at init. A game gets 256 KB / 64
    KB (`Renderer::kGameTransientVb/Ib`), the editor 1 MB / 256 KB. A server has
    no bgfx. The pools still grow past the floor: the 50k scene's first frame
    grows the vertex pool to fit its instance data.
  - **Contract, revised.** It said a host that sets no sizes gets bgfx's
    defaults. With pools that grow on demand, a default floor costs only a
    resize on the first heavy frame, so a host that sets nothing now gets the
    game floor; the player goes through the C API, which has no field for it,
    and is exactly the host this is for.
  - **Running out.** A transient allocation can now fail only at bgfx's 1 GB
    cap or when buffer handles run out. The debug-line pass drew all of a
    frame's lines or, silently, none; it now draws what fits under an engine
    ceiling (`ForwardPipeline::kMaxDebugLineVertices`, 512k vertices) and under
    what bgfx can give, counts the rest in `SubmitStats::
    debugLineVerticesDropped`, and reports once per frame (the frame number
    reaches the pipeline as `RenderContext::frameNo`). The ceiling is what
    stops a kit drawing without bound from growing the pool toward 1 GB. ImGui
    stopped silently on a shortfall and now says how many draw lists it lost.
    Instancing already fell back to per-item draws, and the output pass
    already warned.
  - **`BGFX_CONFIG_MAX_DRAW_CALLS` stays at 16 383.** With dynamic storage it
    reserves nothing, so lowering it saves no memory; and bgfx counts draws per
    frame across every view, where the editor's frame holds the scene view's
    (up to the pipeline's 4 096), the shadow pass's, the game view's and
    ImGui's. The reason is in the root `CMakeLists.txt`.
  - **Measured**, Metal, empty project, three `engine_host` runs each (bgfx's
    heap from a new counter on the engine's bgfx allocator, `rdev::
    deviceHeapLive/Peak`, logged at renderer shutdown):

    | | bgfx defaults | after |
    |---|---|---|
    | bgfx heap, `engine_host` | 19.75 MB | 4.36 MB |
    | Rendering tag, editor | 19.80 MB (peak 20.26) | 6.28 MB (peak 6.74) |
    | empty frame `work` p50 / p99 | 0.02 / 0.05-0.07 ms | 0.02 / 0.05 ms |

    The 50k stress scene is unchanged: the same draws and instancing (one
    instanced submit covering 18 873 items), 1 189 KB of transient data a frame,
    extraction 1.87 / 1.97 ms (noise), 6.6 / 6.7 fps; bgfx's heap there peaks
    at 7.91 MB with the pool grown to fit.
  - **The gate is its own** (WO-061 has not landed):
    `tests/device_heap_budget_test.cpp` opens an empty project in a hidden
    window, draws 30 frames and fails above 4.36 + 1.5 MB (the margin covers
    backend differences: Metal's context and uniform cache are about 2 MB).
    Skips (77) without a display. bgfx's defaults put back read 19.63 MB and
    fail it.
  - WO-050's log carries a dated correction.
