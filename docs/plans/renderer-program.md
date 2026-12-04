---
status: plan
covers:
  - src/render/
---
# The renderer programme — one AAA renderer, on a reusable substrate

> **Status: plan. Nothing here is built.** No `verified:` date, because there is
> nothing as-built to verify. This document decides *what we are doing and in what
> order*; `docs/plans/rhi-design.md` holds the GPU-driven design itself and stays
> the technical reference for G2–G8.

## 0. The decision, in one paragraph

We are building **one renderer, designed for a AAA game engine, iterated for about
a year toward AAA quality and performance** — and we are drawing the reuse boundary
*below* it, not through it. The graphics backend and the GPU-driven substrate are
built to be reused by other 3D applications. The renderer on top of them is ours,
opinionated, and free to stay that way. Developers get control through the **render
graph** and the **material/shader system**, not by replacing the renderer.

## 1. Why the boundary is below the renderer, and not through it

The tempting version of this project is "a renderer that serves a game engine and a
CAD application equally." That is the version that explodes, and the reason is a
single rule:

> **A shared component stays simple when it has one job and no opinion about the
> domain. It explodes when it must satisfy conflicting requirements from different
> domains.**

Applied honestly, layer by layer:

| layer | its job | game vs CAD vs a texturing tool | verdict |
|---|---|---|---|
| **RHI** | talk to the GPU | identical | **share** |
| **Substrate** — persistent instances, compute cull, indirect draw, bindless, render graph | draw N things fast | identical; all three want exactly this | **share** |
| Materials / shading model | look right | PBR vs flat + section caps vs live preview | **do not share** |
| Lighting, shadows | — | cascades vs studio three-point vs none | **do not share** |
| Passes | — | opaque/transparent vs edges/picking/section | **do not share** |
| Post chain | — | TAA, bloom vs crisp AA vs none | **do not share** |

The word "renderer" is what does the damage: it bundles a domain-free substrate
with the most opinionated code in a 3D application.

**The industry evidence points the same way.** bgfx is used by thousands of
unrelated products — including, today, both this engine and vCAD. NVRHI is reused
by RTXDI, RTXGI and Donut, and it deliberately does not compile or reflect
shaders. AMD's RPS is a render graph extracted as a standalone product, and it has
been quiet since 1.1 in 2023 — a middle layer with no product on top does not
sustain. Filament is an excellent *renderer* and is rarely used outside its
intended domain, because its opinions about materials and lighting cannot be
removed.

> **RHIs and substrates get reused across domains. Renderers get forked.**

So: share the substrate, keep the renderer, and let a second consumer bring its
own thin renderer. Adding CAD edge rendering never touches the game path; adding
skinning never touches CAD. The "justify every feature for two consumers" tax that
would otherwise be charged on every future feature is not charged at all, because
the shared layer has no domain features to argue about.

### 1.1 What this costs, stated once

Two consumers is still a real constraint on the shared layer, and it lands in
exactly one place: **Metal is a shipping backend, not a dev backend.** vCAD ships
on macOS and iPad, where Metal is the only backend that exists. `rhi-design.md`
axiom 6 said the opposite until 2026-08-28 and has been corrected.

The backends are **Metal 4 and Vulkan 1.3, and there is no third.** Between them
they reach macOS, iPadOS, iOS, Windows, Linux, Steam Deck and Android — every
platform either product ships on. D3D12 adds exactly one that neither covers,
Xbox, and that is its trigger.

Cutting from three backends to two is the single largest complexity reduction
available in this programme, and it costs nothing shipped today. `rhi-design.md`
§9 names the dominant unschedulable risk as the driver quirks bgfx absorbs for
free, rediscovered one vendor at a time; a third backend multiplies that, plus its
validation setup and its CI leg, forever, for one developer.

**Metal 4 is what makes two sufficient rather than a compromise.** Metal 3 tracked
resources implicitly and was genuinely a different shape. Metal 4 is explicit —
untracked resources with explicit barriers, `MTL4ArgumentTable` instead of
per-resource binding, residency sets, reusable command buffers — which is
Vulkan's shape. Enough divergence remains (residency sets vs memory heaps,
argument tables vs descriptor sets, the queue model) that satisfying both keeps
the abstraction honest, which is what leaves D3D12 a later *backend* rather than a
later *redesign*.

## 2. Where developers get control

Three tiers, from `renderer-architecture.md` §3, with the emphasis this programme
puts on each:

| tier | you change | you keep | this programme |
|---|---|---|---|
| **1. Material + shader** | shading model, inputs, blend state | everything else | **P5** — the art-direction surface |
| **2. Render graph** | which passes run, in what order | extraction, visibility, submission | **P4** — the primary control surface |
| **3. Pipeline replacement** | everything after the scene | scene + visibility | exists, kept, rarely the answer |

Tier 2 is the one this document promises. A render graph whose passes declare
their reads and writes is what makes "add an outline pass", "drop bloom on the low
spec", and "insert an ID pass for picking" additive rather than a fork. It is also
what derives barriers and aliases transient targets, which on a 128 MB VRAM floor
is not an optimisation but the difference between a post chain fitting and not.

## 3. The two facts that set the order

**Fact one: extraction is the bottleneck, not submission.** At 50 000 real props the
frame is **CPU 24.8 ms against GPU 9.11 ms**, and `Render.extract` is **18.8 ms of
that 24.8** — the rest is expand 3.2, submit 1.4, cull 0.85, shadow 0.19
(`issues.md` R20). An RHI rewrite does not touch the 18.8. The fix is to stop
rebuilding the frame every frame — a **retained scene** the host mutates with
deltas, which is also exactly what a persistent GPU instance buffer is. One
mechanism, both problems.

> **18.8, not 24.8, and the distinction is load-bearing.** 24.8 ms is the whole CPU
> frame; extraction is 18.8 of it. Five documents in this tree had attributed the
> frame total to `Render.extract`, which overstates P3's ceiling by 32% — the win
> available to a retained scene is bounded by 18.8 ms, not 24.8. Corrected
> 2026-09-05; `issues.md` R20 is the source and always had the breakdown.

> **Re-measured 2026-10-01 (WO-019): fact one no longer holds at that size.**
> Same scene shape as R20 (`gen_fuzz_scene --objects 50000 --seed 1`: 176 real
> meshes, 25% movers, 15% parented), `build-prof`, windowed `engine_host`:
> `Render.extract` is **4.0–4.6 ms**, GPU 6.35 ms average, frame vsync-paced.
> The work since R20 (LOD, extraction and cull streams, the WO-046/048 fixes)
> took the bottleneck P3 was built for down about 4x. P3 is still the
> scene-representation decision §9 argues for, and still what a GPU-driven
> renderer needs; but its *performance* ceiling at 50 k objects is now ~4.6
> ms, not 18.8, and the case for P3b–P3d should be re-made on a measured curve
> (§9.10) at 100 k–500 k rather than on R20's number. Not rewritten here: the
> order of the programme is a decision for its owner, and this is the evidence.

**Fact two: we have never tried GPU-driven rendering on the backend we already
have.** bgfx has compute dispatch, `createIndirectBuffer`, storage buffers and
`submit(view, program, indirectHandle)`. This engine has **zero call sites** for
any of them. What bgfx genuinely lacks is *bindless*, and bindless is what blocks a
GPU-driven path over a scene with **per-object textures** — not one whose per-object
variation is an index into a parameter buffer.

So the first move is a spike, not a backend.

## 4. Phases

### Phase ids, and why they are prefixed

Three renderer documents run phase sequences, and until 2026-08-28 all three
numbered from 1 with no prefix. **"Phase 4" meant three different things, one of
them already finished:**

| | | "Phase 4" was |
|---|---|---|
| **A** | `renderer-audit-and-plan.md` | submission efficiency — **done** |
| **P** | this document | the render graph — not started |
| **G** | `rhi-design.md` | porting the forward pipeline — not started |

`roadmap.md` and `renderer-architecture.md` both cite the **A** sequence
("done (A1)", "finish A5"), so a commit message saying "Phase 4" was ambiguous
between finished work and two unstarted plans. Hence `A`/`P`/`G`.

Two letters are deliberately NOT used. `R` is the audit's **finding** ids
(`R1`–`R20`), which appear throughout these documents. And `D` — the obvious
choice for a *design* document — was tried and rejected: `rhi-design.md` names
**D3D12** fourteen times, so a phase called `D3` sits next to it and reads as a
typo. `G` is for the GPU-driven substrate that document exists to specify.

### How P maps onto G

`rhi-design.md` is the technical reference and keeps its own sequence, because it
orders the work by *dependency* while this document orders it by *when it pays*.
They are not a renaming of each other:

| this document | `rhi-design.md` | note |
|---|---|---|
| P0a | G0a | the same spike |
| P1 | G1 | de-contaminate |
| P2 | — | closing the seam is this document's; G folds it into its §7 step 1 |
| P3 | — | the retained scene is this document's addition, and its largest one |
| P4 | G5 | **reordered.** P4 builds the graph on bgfx, before any RHI; G5 builds it on `rhi`, after |
| P5 | — | materials/shaders as assets is this document's; G has no equivalent phase |
| P6 | G0b | **reordered.** G gates almost everything on the GPU farm; P defers it until the first claim that needs it (§3.1 there) |
| P7 | G2 | `rhi` core |
| P8 | G4, G6, G7, G8 | port, GPU-driven, RT, mesh shaders |

**One gap this mapping exposed: `G3`, the shader toolchain, has no P phase.**
`rhi-design.md` §5 calls it "the hidden 40% of the project" and §10 names a
6-week slip in it as a reason to stop — and P8 cites only "§8 G4–G8", so the
single item both documents agree is the most likely sinkhole is the one the
schedule has no row for. It has to become its own P phase before P7 starts.
Recorded here rather than silently folded into P8, because a 40% risk item
without a row is how it arrives as a surprise.

### The phases

Each must be independently defensible. P0a–P3 need no GPU farm and no new
backend; that is deliberate, because `rhi-design.md` §3 was gating structural work
behind a measurement rig it does not require (corrected in §3.1 there).

| # | Phase | Exit criterion |
|---|---|---|
| **P0a** | **The bgfx GPU-driven spike.** Compute cull → compacted indirect args → indirect draw, per-instance material index from a storage buffer, on the 50 k fuzz scene. | Extraction stops dominating, **or** we can name the exact wall in one sentence. Weeks. **This decides whether P5–P8 are worth a year.** |
| **P1** | **De-contaminate.** The **five** files that mix loading with GPU upload (`asset_service.cpp`, `async_loader/upload.cpp`, `mesh_loader.cpp`, `gltf_importer.cpp`, `assimp_importer.cpp`); `Renderer` behind a pointer in `runtime.h`. | `engine_runtime` links for a server target with no graphics libs; tests green. |
| **P2** | **Close the seam.** Opaque handles; `RenderContext`/`RenderView` stop naming `bgfx::TextureHandle`, `FrameBufferHandle`, `ViewId`. Stable `objectId` on `RenderItem`. | A second backend is *expressible*. `include/engine/render.h` exposes no bgfx type. |
| **P3** | **Retained scene.** Three mechanisms (§8.2) — a **heap sub-allocator** over one instance buffer, a **sparse uploader** that pushes only dirty ranges, and **one apply point per frame** — plus the **lifetime model** they need to be correct (§9). Host mutates via create/destroy/setTransform/setVisible. | Extraction becomes **O(dirty)** rather than O(total), demonstrated as a *curve* over `--objects 50k/100k/250k/500k`, not a single number (§9.10). The 18.8 ms is the ceiling on the win. |
| **P4** | **Render graph.** Passes declare reads and writes; barriers derived, transient targets aliased. Topology **cached and invalidated on change**, not rebuilt per frame (§8.3). | Shadow + opaque + one post pass through the graph; peak VRAM measurably below the hand-managed version. **Tier-2 control ships here.** The bgfx/RHI coexistence seam has a defined barrier contract (§8.4). |
| **P5** | **Material + shader assets.** Data-driven materials, pluggable shading model, cooked shader variants through the DDC. | A project supplies a cel shading model without forking the engine. **Tier-1 control ships here.** |
| **P6** | **GPU measurement lane** — one NVIDIA + one AMD box on the farm. | bgfx's current numbers reproduced on discrete hardware. Gates everything after it. |
| **P7** | **`rhi` core** — device, queues, timelines, resources, bindless, command lists. **Metal 4 + Vulkan 1.3, designed together. No third backend.** | One triangle on both, under validation layers, zero warnings. |
| **P8** | **Port the forward pipeline, no per-draw uniforms**, then GPU-driven, then RT / mesh shaders. | As `rhi-design.md` §8 G4–G8. |

P6–P8 are `rhi-design.md`'s project (its G2–G8), unchanged except for backend
priority. P0a–P5 are this document's, and every one of them is worth doing even if
the RHI is never built.

**Corrected 2026-08-28 while prefixing the sequences.** This paragraph read
"P5–P8 are rhi-design.md's project / P0a–P4 are this document's", which
put the boundary in the wrong place: P5 (Material + shader assets) is this
programme's own — §2 lists it as where Tier-1 control ships, and `rhi-design.md`
has no equivalent phase. §5's cost table already used the 6–8 boundary, so the two
sections disagreed. They now agree, and the gap that disagreement was hiding is
visible: **P5 has no cost line in §5.** It is left unstated rather than filled in
with a number nobody measured.

## 5. The costs, all of them

| cost | size |
|---|---|
| P0a–P4 | weeks each; the whole group is months, not a year |
| P6–P8 (`rhi-design.md` §9, its G2–G8) | ~6 months to beat what exists, ~1 year to the full vision |
| **Retained-mode lifetime bugs** | permanent, a new bug class immediate mode cannot have |
| **Testability regression** | `rworld::` is GPU-free pure functions with headless tests today. GPU-driven moves cull and draw counts onto the GPU, where `SubmitStats` cannot see them. `rhi-design.md` §6 has the mitigation: the CPU path is the readback oracle, not vestigial code |
| **Driver quirks** | the dominant unschedulable risk; bgfx absorbs ~15 years of them for free |
| **Two backends** | Metal 4 and Vulkan 1.3. Metal has a shipping product on it, so it cannot be the neglected one. D3D12 is deferred; Xbox is its trigger |
| **The low-end floor is unresolved** | `renderer-architecture.md` makes Intel UHD 630 the acceptance test; `rhi-design.md` §11.3 now records the tiered spec that reconciles it — GPU-driven reaches that floor, mesh shaders and RT do not and must be optional tiers |
| **No golden-image testing** | still the reason `src/render` is `tier: working`; P6 is what finally makes it possible |

## 6. What would make us stop

- **P0a moves nothing and names no wall.** Then the bottleneck is not where
  this document says, and the answer is incremental extraction and job-system work.
- **P3 lands and extraction is still the frame's cost.** Then the retained
  scene was the wrong mechanism and P7–P8 are unjustified.
- **P6 shows the GPU is nowhere near the limit on discrete hardware.**
  `rhi-design.md` §10 already says this and it still holds.
- **The shader toolchain slips past ~6 weeks** — the classic sinkhole.

## 7. Open decisions

1. **Does the RHI compile shaders?** Recommend **no** — it takes bytes, the cooker
   stays host-side. NVRHI's choice, and it is what stops a second consumer
   inheriting our content pipeline.
2. **Bindless-only, or binding sets?** Recommend keeping `rhi-design.md` axiom 2
   (bindless-only) — GPU-driven at 50 k objects needs it — while recording that
   every reusable RHI shipping today chose binding sets, explicitly for validation.
3. **The three floors, written down as tiers.** `rhi-design.md` §11.3 now carries
   the desktop reconciliation (UHD 630 survives GPU-driven; mesh shaders and RT
   become optional tiers). The **iPad floor is still unstated** — argument buffers
   and `MTLIndirectCommandBuffer` set it — and it has to be a number before P7.
4. **Does vCAD adopt the substrate, or stay on bgfx?** It can stay on bgfx through
   P0a and adopt later. Nothing in this plan requires deciding now, and that
   is intentional.
