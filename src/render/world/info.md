---
status: as-built
tier: working
verified: 2026-12-04
covers:
  - src/render/world/
tests:
  - tests/render_world_test.cpp
  - tests/render_scene_test.cpp   # the retained scene: ids, fence, apply, diff (P3a)
  - tests/change_stream_test.cpp  # written incrementally from the change streams (P3b, WO-072)
---
# Render world — the machinery half of the renderer


## The retained scene, phase two: written from the change streams (WO-072)

Since WO-072 the table is written INCREMENTALLY. `RenderScene::applyChanged`
writes only the rows marked dirty and retires the reported owners that
produced no row; `apply` (wholesale) is kept for the frames that rewrite
everything. Which rows are dirty is decided by `render/retained_input.h`
(it knows flecs and the components, so it is not in this directory): the
world's change streams for Transform, PrevTransform, MeshRenderer,
SkinnedMesh, Disabled, Prefab and `(ChildOf, *)`; a row still interpolating
(alpha < 1, history differs); and every parented row, whose matrix depends on
ancestors its own reports do not cover. The first frame, a mesh or skeleton
added or removed (`AssetRegistry::revision`, `SkeletonRegistry::revision`),
and interpolation switching on or off rewrite the table.

The rebuild-and-diff check now means what P3a said it would: diff mode
captures every row, writes only the dirty ones, and compares against a
rebuild, so a writer that did not mark is named by entity and column
(`change_stream_test` §7 shows one caught).

Measured 2026-11-28 on the same `gen_fuzz_scene --objects 50000 --seed 1`,
`build-prof`, windowed `engine_host`. **Its 12 506 movers had never moved**,
in WO-019's measurement either: the scene's `"spinner"` key had no reader
(Spinner doubled as the demo grid's never-saved marker). Since `core.Spinner`
they turn. A copy with 12 506 dynamic rigid bodies dropped onto a floor was
also run, for physics' marked write and bodies going to sleep.

| | `Render.extract` | `Render.table` | rows written per frame |
|---|---|---|---|
| table off, spinners turning | 4.2 ms | — | — |
| table on, spinners turning | 5.8 ms | 0.21 ms | 18 184 (spinners and the 7 550 parented rows) |
| table on, bodies falling | 5.3–5.9 ms | 0.13–0.30 ms | ~9 600 moving, then 7 556 asleep |
| diff mode, spinners, 900 frames | 10.3–10.4 ms | 4.4 ms | green on every frame |
| diff mode, bodies falling, 1 500 frames | 10.0–10.8 ms | 4.7–5.0 ms | green on every frame |

With the table on, the declared writes cost something too: `Sim.prevSnapshot`
1.7 → 2.15 ms and `Sim.spinner` 0.55 → 0.85 ms per step for ~12 500 marks.
With nothing subscribed they cost nothing.

Extraction still computes every item, so turning the table on still costs
about what it did; P3c, extraction reading the table, is what removes that.

## Purpose
Separate **what the frame looks like** from **how the frame gets drawn**.

`IRenderPipeline` has always been advertised as the customization point: swap it
and your game looks different. It was not usable as one. Culling, sort order,
batching and light packing all lived *inside* `ForwardPipeline`, so a studio that
wanted a cartoon look — different shading, nothing else — had to reimplement
frustum culling to get it. That is the gap this directory closes
(`docs/architecture/renderer-architecture.md` §3, §5).

Everything here is **GPU-free**. Nothing includes bgfx; nothing dereferences
`Mesh`. That is a hard constraint, not a stylistic one, and it buys two things:

- **Testability.** `src/render` has no GPU harness, which is exactly why its
  pipeline was tier `prototype` with no test that could fail. Culling and sort
  order are the two things in a renderer that fail *silently* — geometry pops out
  of existence at the screen edge, batching quietly collapses to one draw per
  object, and neither crashes. `tests/render_world_test.cpp` asserts both.
- **Reuse.** A replacement pipeline calls `buildVisibleSet` and `packLights` and
  spends its effort on shading instead.

## Threads, without depending on the runtime

The frustum test is the hot loop here (`Render.cull` was the largest phase in the
render path at 50 000 objects), so it runs on the job pool — but this directory does
**not** include `core/jobs/jobs.h`. Being GPU-free *and* runtime-free is the whole
reason everything here is unit-testable, and a hard dependency on a live pool would
spend that. (The job system moved into core on 2026-10-01, WO-046, so including it
would no longer break runtime-freedom; the injection still earns its keep, because a
test can run the same code serially, or on a pool it controls.)
`buildVisibleSet` takes an injected `rworld::ParallelForFn` instead;
`ForwardPipeline` supplies one backed by `jobs::parallelFor`, and `nullptr` runs
serially.

That indirection also bought the test that matters. `render_world_test` runs one
world four ways — serial, one range at a time, ranges in **reverse**, and one OS
thread per range — and demands byte-identical draw lists. Identical rather than
merely equivalent, because a survivor is written at its own item index rather than
appended: no two ranges touch the same memory, and surviving order is item order
however the work was scheduled.

`sortDraws` is **stable**, unlike the `std::sort` it replaced. Draws with equal keys
keep item order, so a frame orders coincident draws the same way every run — a
prerequisite for treating "byte-identical submit counters" as evidence of anything.

## Known limitations
- **`BlendClass` is always `Opaque` today.** `RenderItem` does not carry a blend
  class yet, because the pipeline has no transparent path wired. The sort key
  handles transparency correctly; nothing produces it. Stated rather than hidden.
- **65,535 live materials and 2,097,151 live meshes, hard.** The sort key's
  widths (16 and 21 bits). The registries refuse an id past them, logged by name,
  and the load fails as a missing one would (WO-115); release builds no longer mask.
- **`kMaxLights = 16`, hard.** Lights past the cap are dropped. The fix is
  clustered forward (`docs/architecture/renderer-architecture.md` §2), not a bigger array.
- **LOD selection decides the level, not the visibility.** `selectLod` can never
  return "invisible": a max-draw-distance rule is a separate feature, and merging
  the two is how objects vanish unaccountably. It also does not cross-fade —
  switching levels is a hard pop today.
- ~~**No instancing yet.**~~ Live since R5: `ForwardPipeline` walks
  `batchRunLength` and collapses runs into one instanced submit.
- ~~**Single-threaded.**~~ `buildVisibleSet` takes an injected `ParallelForFn` and
  runs over ranges on the job pool (R16); `sortDraws` is a stable radix sort.
