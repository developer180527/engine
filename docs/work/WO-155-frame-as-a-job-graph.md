---
status: plan
id: WO-155
title: The frame as a job graph, and the renderer off the main thread — a design first
program: providers
priority: P1
size: L
state: todo
depends: []
touches: [src/runtime/, src/core/jobs/, src/render/renderer/device.cpp, include/eng/eng_world.h]
source: the architecture review of 2026-12-10, its one structural finding
---
## Why
The whole frame runs on the main thread: one `EngineRuntime` ticked there, bgfx single-threaded (`renderFrame` before `init`), uploads drained there, extract reading the live world there. Parallel work sits inside steps (animation, `buildVisibleSet`, Jolt), joined before the next. Rendering, streaming and netcode can be added later; the threading model cannot, as every system written meanwhile assumes one thread (ScriptHost's deferral, the change streams, the C API's owner and iteration state).

## Done when
- [x] the design, [frame-graph.md](../architecture/frame-graph.md), reviewed by the owner before code (approved 2026-12-10)
- [x] stage 0: PrevTransform and the render list cost what changed, the 50 000-object step measured before and after (frame-graph.md; `render_list_test`, `prev_snapshot_test`)
- [ ] stage 1 (after WO-099's items 3 and 5): present on forward-bgfx's own thread, DR-0008's cadence runs and a TSan lane
- [ ] stage 2: parallel systems by declared access (`EngSystemDesc::parallel`), the determinism gate across worker counts, `soak_engine`

## Contract
eng_world.h's threading section is written before the code. A kit that declares nothing runs as today, on the main thread between stages.
## Log
- 2026-12-10: stage 0 done. A quarter moving 6.57 → 3.45 ms (contract), 4.72 → 2.6 ms (IRenderer); 1 in 40 moving 0.81 ms. Mostly uncached queries (BUG-0292); then PrevTransform from a stream and the retained render list, which `render_list_test` checks against a fresh extraction (TSan too).
- 2026-12-10: design written from a sampled bench: bgfx's backend is 2% of the 50 000-object step, `SceneExtractor::build` 38% and the PrevTransform copy 20% (both walk the whole world), so bgfx's render thread is not the first slice; whole-world walks go first (stage 0), then the overlap. The dependency on WO-099 is stage 1's only.
- 2026-12-10: opened. Today's 50 000-object frame: 6.07 ms through the contract, 4.7 ms through IRenderer (67279c95), one thread. forward-bgfx's change-stream copy (`mirror()`) is the seam: it already reads only what changed, at one point in the frame.
