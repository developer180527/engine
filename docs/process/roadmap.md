---
status: decided
verified: 2026-12-11
---
# Roadmap: the order of the big pieces, and what we won't build

Three questions, three documents. Only one of them is written by hand:

| question | where | kept true by |
|---|---|---|
| What is true right now? Tiers, tests, stale docs | [`ENGINE_STATUS.md`](../../ENGINE_STATUS.md) | generated from the tree |
| What do I do next? | [`docs/work/BOARD.md`](../work/BOARD.md), or `python3 scripts/work_orders.py brief` | generated from the work orders |
| **Why that order, and what are we deliberately not building?** | **this file** | a person, when the strategy changes |

**This file holds no numbers, no tier lists and no "next" items.** They are the
parts that went stale: until 2026-09-30 it said 20 subsystems and 6 hardened
while `ENGINE_STATUS.md` said 22 and 9, it called the Windows build unable to
run while CI gated on both Windows legs, and it said LOD had no decimator a
month after one landed. A number copied here is a number that will be wrong.
Status is `decided`: revisit it when the strategy changes, not when code does.

Maturity uses the ladder in [`engineering-standards.md`](engineering-standards.md):
`prototype → working → hardened → production`. Nothing is `production` until a
shipped game has run on it.

---

## 1. The shape of the engine

The **offline half is the strong half.** The cook stack (content-addressed DDC,
thermal governance, memory-budgeted admission, out-of-process crash isolation,
GC) is the most mature part of the engine and is genuinely studio-shaped.

The **online half carries the risk.** The renderer holds the hardest
requirement, 60 FPS on a 128 MB-VRAM integrated GPU, and it is the part a
headless test can see least of.

## 2. The order, and why

**1. Correctness before architecture.** Anything that silently loses the user's
data comes first: a lost authored mesh (WO-029) or a skeleton dropped by the
cook (WO-002). A P0 on the board cannot be parked.

**2. Context before scale.** Work on this engine is intermittent, so a resumable
queue and a one-command re-entry (`brief`) came before any programme that spans
more than one session. See [`docs/work/README.md`](../work/README.md).

**3. Renderer: retained scene before a custom RHI.** *(Superseded in part by
DR-0012, 2026-10-05: the RHI is now a standalone library, librhi, built in its
own repository and not gated on the retained scene. What still holds below is
the renderer's own order: retained scene, then the render graph when needed.)*
An RHI's shape is set by what its consumer asks of it. Built against today's immediate-mode renderer, it
would be optimised for a consumer we are about to replace. So the retained scene
(P3) lands on bgfx first, and the RHI stays in research (a throwaway spike)
until P3 has said what it needs. The renderer orders now: WO-099, WO-090, WO-133
on [the board](../work/BOARD.md).
- *The render graph comes after the need for it.* Two passes do not need a
  graph. Post-processing creates the need, and that is tier-2 customisation,
  worth building only once tier-1 (material + shader) is proven.
- *The GPU backend is chosen at runtime by the RHI, not bolted onto bgfx.*
  Building it on bgfx means building it twice.

**4. Assets: an engine-owned import format before new formats or the cook
split.** Today each source format has a complete cook path of its own, so a new
format is a third copy. `ImportedScene` makes it one front end. The cook-library
split comes after it, because the split depends on what it is splitting.

**5. Portability: make the gaps loud, then close them.** An unknown OS becomes a
compile error with a to-do list before any `os::` layer exists. A port then
fails to build instead of building the wrong thing.

**6. Providers: finish audio's outbound seam before any physics ABI.** Learn
what a provider ABI costs on the smaller subsystem, before freezing a bigger one.

**7. Contracts before independent work.** Every boundary states what a caller
gets before the real implementation exists (null, stub, fake or a pending job),
so each side can be built on a different day. The rule and the registry:
[`docs/contracts/README.md`](../contracts/README.md).

**8. Architecture: the C API's foundations before any provider moves.**
The engine's target shape is one C API over a fixed core with swappable
providers ([`ARCHITECTURE.md`](../../ARCHITECTURE.md), DR-0028, DR-0029). Its
pieces depend on each other in one direction, so they are ranked on the board
(`rank:` in each order) in this order:
1. **The frame and the main window** (`engStep`): useful at once, and it proves
   the C API's frame model on today's internals before anything else moves.
2. **Component schemas and one serializer**, unknown components kept: every
   later step names components by registered schema.
3. **The change stream**: what every provider that keeps its own copy of the
   world reads.
4. **The world through the C API**, flecs off the boundary.
5. **Physics on it**, with providers chosen from a registry that refuses by
   name: the smallest real provider proves the path.
6. **The renderer contract**, proven by the null renderer, before the librhi
   renderer is built on it.

Before any of it, the rules the API already promises are kept: what an outside
review reproduced in the wrapper and the C API (WO-112, then WO-113) goes first,
because every later step is built on those calls.

Asset and shipping work (engine-owned formats, nothing built at runtime, a
shipping build without dev machinery) does not depend on this path and fills
the second active slot.

**9. Internal until games prove it (DR-0046, 2026-12-11).** Over all of the above: no public API
promise until 3 to 5 shipped games of different kinds; one boundary (the C API); one transition
at a time, in DR-0046's order; one renderer, forward-bgfx, until a game needs another; one OS
layer; no asset authoring. What a shipped game needs comes first.

## 3. Known, and deliberately not scheduled

- **Networking.** `modules/net` is an FFI seam with nothing behind it, and the
  transport is undecided. It waits for a game that needs it.
- **Cascaded shadows, occlusion culling, texture streaming.** These are renderer
  phases, after the render graph (WO-133).
- **wgpu and librhi renderers, the plugin ecosystem, the API's public promise.** Parked by
  DR-0046 until a game needs a second renderer, or until the first public 1.0.

## 4. Explicitly not being built

- **A material node graph.** Features are a closed list the shader author
  declares. That is the rule that keeps the permutation matrix cookable in full,
  with no stripping infrastructure (`src/assets/cookers/shader/info.md`).
- **PSO baking.** bgfx exposes no PSO API, and every backend already caches
  internally. Revisit with the custom RHI, not before.
- **A fiber job system.** The engine's own scheduler (DR-0036) is sufficient at this scale.
- **A renderer ABI offered outside the engine.** The renderer contract (DR-0039) is the seam
  for swapping renderers during development; a shipped game links one (DR-0046).
- **Asset authoring.** Modelling, painting, sculpting, sound design: other programs make the
  files; the engine imports, cooks and tunes them (DR-0046).
