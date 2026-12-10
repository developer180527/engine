---
status: plan
id: WO-155
title: The frame as a job graph, and the renderer off the main thread — a design first
program: providers
priority: P1
size: L
state: todo
depends: [WO-099]
touches: [src/runtime/, src/core/jobs/, src/render/renderer/device.cpp, include/eng/eng_world.h]
source: the architecture review of 2026-12-10, its one structural finding
---
## Why
The whole frame runs on the main thread: one `EngineRuntime` ticked there, bgfx single-threaded (`renderFrame` before `init`), uploads drained there, extract reading the live world there. Parallel work sits inside steps (animation, `buildVisibleSet`, Jolt), joined before the next. Rendering, streaming and netcode can be added later; the threading model cannot, as every system written meanwhile assumes one thread (ScriptHost's deferral, the change streams, the C API's owner and iteration state).

## Done when
- [ ] a design, `docs/architecture/frame-graph.md`, reviewed before code: jobs with declared reads and writes (WO-072's writes the start); sim N+1 overlapping render N, and what extract copies so no renderer reads the live world; bgfx's render thread and the wgpu/librhi encoders; what stays main-thread (window, input, Lua, C callbacks); the C API's per-call threading contract; structural changes merged in a fixed order (determinism); a still world schedules nothing (idle cost)
- [ ] the first slice: render N while sim N+1 steps, forward-bgfx on bgfx's render thread, measured in build-inst on the 50 000-object scene against today's frame
- [ ] `determinism_gate_test`, the sanitizer lanes with TSan for the overlap, and `soak_engine` pass

## Contract
eng_world.h's threading section is written before the code. A kit that declares nothing runs as today, on the main thread between stages.
## Log
- 2026-12-10: opened. Today's 50 000-object frame: 6.07 ms through the contract, 4.7 ms through IRenderer (67279c95), one thread. forward-bgfx's change-stream copy (`mirror()`) is the seam: it already reads only what changed, at one point in the frame.
