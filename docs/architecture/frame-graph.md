---
status: plan
covers:
  - src/runtime/runtime_frame.cpp
  - src/runtime/runtime_sim.cpp
  - src/render/scene_extractor.cpp
  - src/render/bgfx_renderer_provider.cpp
---
# The frame as a job graph (WO-155)

> **Approved 2026-12-10.** Three stages, each measured before the next; only stage 1 waits on WO-099.

## Where a frame's time goes
`eng_renderer_contract_bench contract` (build-inst, 50 000 cubes, a quarter moving, a tenth parented): **6.57 ms** a step, median, before stage 0. Sampled, main thread:

| | share | grows with |
|---|---:|---|
| `SceneExtractor::build`: the renderer's copy walked into a `RenderView` | 38% | the world |
| simulation, of which the PrevTransform copy of every Transform is 20% | 30% | the world |
| extract: forward-bgfx's `mirror()` | 13% | what changed |
| `ForwardPipeline::render`: the draws | 3% | what is seen |
| bgfx's backend: `renderFrame`, Metal submit | 2% | what is seen |

Three conclusions:
1. **bgfx's own render thread moves 2% off the main thread.** DR-0008 stands for that switch: bgfx stays single-threaded on whichever thread owns it.
2. **58% of the frame walked the whole world while a quarter of it moved**: cost that grows with the world is removed before anything is overlapped.
3. **What remains splits at extract.** Present reads only the renderer's own copy, never the engine's world, so render N can run while sim N+1 steps.

## Stage 0: cost what changed (one thread, no dependency)
**Done in part (2026-12-10): most of the "walk" was flecs searching tables.**
Reused queries were built uncached (flecs caches only a system's or a named
one's), so each frame searched every Transform table, one per parent here.
`WorldQueryCache` and the stored per-frame queries are cached now;
`primaryView` keeps the runtime's camera finder (it made a query a frame);
PrevTransform is copied from the simulation's own Transform stream, begun once
there is something to copy and ended with the Play (writes in place must be
declared: BUG-0293). Step, 50 000 objects: contract 6.57 → 6.20 (stream) →
4.60 (cached) → **3.80 ms** (finder); IRenderer 4.72 → **2.83 ms**.

**Left: the retained render list.** Extraction is still about 1.3 ms (half of
it the parented items' ancestor walks), `mirror()` 0.9, the simulation 0.4.
forward-bgfx keeps items, spheres and keys between frames and rewrites only
what `mirror()` touched, every item still interpolating and a moved parent's
children: about half of extraction with a quarter moving, nearly all when still.

## Stage 1: render N overlaps sim N+1 (after WO-099)
```
main:      poll · sim N · extract N ─┐ poll · sim N+1 · [wait] extract N+1 ─┐
renderer:                            └─ present N: build, draw, bgfx::frame  └─ present N+1
```
- **The renderer owns a thread, and bgfx lives on it** (init there, renderFrame
  first, as today: one thread, no bgfx pipelining). Present hands the extracted
  frame to it and returns; the next extract waits until it is done. One frame
  in flight on the CPU, as the contract's "or hands it to the renderer's own
  threads" already allows.
- **Latency is unchanged.** Picture N is still made from sim N and starts at
  once; only the main thread stops waiting for it. This is why DR-0008's
  latency cost (bgfx's API thread racing a frame ahead) does not apply, and
  why its drawable stall should not either: re-measured with its own
  three runs of `engine_host --frames 600`, cadence and worst frame.
- **What has to be true first (WO-099 items 3 and 5):** every bgfx call is the
  renderer's. Today the main thread also uploads through `gpu::`
  (`AssetService::drainUploads`) and draws through `IRenderer`; the editor's UI
  draws through bgfx too (WO-105), so it moves behind the contract or stays on
  the IRenderer path that the editor keeps until then.
- The host's functions (`acquire_asset`, ...) stay frame-thread-only: called in
  extract, never in present. `query_interface` (capture, picking) waits for the
  frame in flight.

## Stage 2: the simulation as a graph
- A step's systems run in stages computed from what they declare: a C system's
  query terms already carry `ENG_ACCESS_READ`/`WRITE`, and `run_after` orders
  them. Systems that touch nothing in common run together on `core/jobs`.
- `EngSystemDesc::parallel` (reserved: "ENG_TRUE is refused by name") becomes
  the opt-in. A kit that declares nothing runs as today, on the main thread,
  between stages. Lua stays on the main thread: one state.
- Structural changes from a parallel system go to that job's command buffer,
  merged in system order and then entity order, so the result does not depend
  on which core ran what (determinism; contacts are sorted the same way).
- eng_world.h's threading section is written before the code: per call, what
  a parallel system may call from a worker; everything else WRONG_THREAD.

## What stays on the main thread
The window and its events (AppKit requires it), the input pump, Lua, kits'
undeclared systems, the C API's callbacks. Audio already has its own thread.

## The rules each stage keeps
- **Idle cost:** a still frame extracts and presents nothing (StillFrame), so the
  renderer's thread sleeps on a condition and no jobs are scheduled.
- **Determinism:** stage 1 does not touch the simulation. Stage 2 passes
  `determinism_gate_test` with one worker and with all of them, hashes equal.
- **Evidence:** stage 0, the bench and `render_golden_test` unchanged; stage 1,
  a TSan lane over the renderer tests plus DR-0008's cadence runs; stage 2,
  the gate across worker counts and `soak_engine`.
