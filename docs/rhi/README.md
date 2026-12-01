---
status: reference
covers:
  - src/render/
---
# The RHI programme

The graphics abstraction that replaces bgfx, and the study that decides whether
it should. This directory is the whole record: the standing decision, the
evidence under it, the design, the migration, and — in [`studies/`](studies/) —
the research that is still being done.

> **Almost nothing here is built.** `src/render/` is bgfx today and stays bgfx
> until [`migration.md`](migration.md) says otherwise. Every file below is a
> design, a measurement, or an open question, and each one says which it is in
> its front-matter `status:`. The one built thing is the library's empty home,
> below.

## Read in this order

| # | Document | Purpose — the ONE question it answers |
|---|---|---|
| 1 | [`decision-record.md`](decision-record.md) | **Should we replace bgfx at all?** The standing answer, and what would reverse it. |
| 2 | [`evidence-bgfx.md`](evidence-bgfx.md) | **What does bgfx actually cost us?** Measured, plus what bgfx is *not* costing us. |
| 3 | [`evidence-coupling.md`](evidence-coupling.md) | **How much of the engine would have to move?** Counted from the tree. |
| 4 | [`method-measurement.md`](method-measurement.md) | **Which of our numbers are trustworthy?** The SoC trap, and what it does and does not gate. |
| 5 | [`design-axioms.md`](design-axioms.md) | **What does this API refuse to do?** Six refusals, including the backend count. |
| 6 | [`design-api.md`](design-api.md) | **What is the API, concretely?** Types, the frame, and what survives from today. |
| 7 | [`design-raytracing.md`](design-raytracing.md) | **What does ray tracing demand of the resource model?** Designed now, built late. |
| 8 | [`toolchain-shaders.md`](toolchain-shaders.md) | **Who compiles shaders after bgfx?** The hidden 40%. |
| 9 | [`testability.md`](testability.md) | **What does GPU-driven cost the test suite?** The strongest argument against the project. |
| 10 | [`migration.md`](migration.md) | **How do we get there without breaking `main`?** Strangle, never rewrite. |
| 11 | [`phases.md`](phases.md) | **In what order, and what does each phase have to prove?** The `G` sequence. |
| 12 | [`open-decisions.md`](open-decisions.md) | **What is still unanswered?** Live questions only; answered ones move out. |
| 13 | [`swappability.md`](swappability.md) | **Does making the renderer swappable cost performance?** Four meanings, one measurement, and the one version we deliberately do not build. |
| 14 | [`headless.md`](headless.md) | **What does running without a GPU actually buy?** Not dispatch — ~18 ns a tick. What Unreal really does for servers, verified, and why G1c needs two mechanisms rather than a choice between them. |

Plus [`workflow.md`](workflow.md) — how a question becomes a study becomes a
decision, and why studies are not allowed to live in the design documents.

## The library's home (WO-057)

DR-0012 makes the RHI a library for more than this engine, so it lives in
[`modules/rhi/`](../../modules/rhi/info.md) as its own CMake project: it
configures alone (`cmake -S modules/rhi`), has its own C ABI header, tests,
sample and installable package, and builds in CI from a checkout with no
submodules. The engine consumes it only as an installed package, through
`find_package(rhi)` and `<rhi/rhi.h>`. `engine_audit` RHI-02 fails any include
across that line, in either direction. What exists is the shell; G2 fills it.

**It stays in this repository until one of these happens, and then it moves
to its own:**

1. **A second consumer.** Another project (vCAD, or anyone's) builds against
   it. Its releases then need their own version line, issues and CI, which a
   directory in an engine repository cannot give it.
2. **Its own release cadence.** The RHI needs to ship a version the engine is
   not ready to take, or the reverse. Two cadences in one tree are two
   histories tangled in one log.
3. **An outside contributor** who should be able to work on it without
   cloning the engine and its submodules.

Not a trigger: size, or the engine's convenience. Moving before any of these
costs a second repository's upkeep for nothing; the rules above already make
the split mechanical, because nothing on either side reaches across. When it
moves, `modules/rhi/` becomes the engine's copy of a tagged release (a
submodule, as `modules/hid` already is, or a fetched package), and RHI-02
keeps guarding the engine's side.

## Where this sits in the renderer programme

[`../plans/renderer-program.md`](../plans/renderer-program.md) decides **order**
across the whole renderer effort and owns the `P` sequence. This directory
decides **content** for the graphics substrate and owns the `G` sequence. The
programme's §4 carries the P↔G mapping and remains the authority on which comes
first.

[`../architecture/renderer-architecture.md`](../architecture/renderer-architecture.md)
is the target renderer *above* this layer — clustered forward, the render graph,
materials. It consumes the RHI; it does not define it.

## Section numbers, and why they were kept

These files were split out of a single 508-line `docs/plans/rhi-design.md` on
2026-09-04. **Twenty-four citations elsewhere in the repo reference that document
by section number** — `§4.5`, `§11.3`, `axiom 2`, `§8 G4–G8`. So the split
preserved the original heading numbers rather than renumbering from 1 in each
file: `design-axioms.md` still opens at `4.1`, `phases.md` at `8`.

That looks odd in isolation and is deliberate. Renumbering would have silently
invalidated every one of those citations — a class of rot with no mechanical
check, since `engine_doctor` reads front-matter and not prose. The old path
`../plans/rhi-design.md` survives as a stub carrying the map below.

| original § | now lives in |
|---|---|
| §0 the answer, §10 what would make me stop | [`decision-record.md`](decision-record.md) |
| §1 measured costs, §2.2 untouched headroom | [`evidence-bgfx.md`](evidence-bgfx.md) |
| §2, §2.1 contamination | [`evidence-coupling.md`](evidence-coupling.md) |
| §3, §3.1 the measurement trap | [`method-measurement.md`](method-measurement.md) |
| §4.1 axioms | [`design-axioms.md`](design-axioms.md) |
| §4.2–4.4 API, frame, what we keep | [`design-api.md`](design-api.md) |
| §4.5 ray tracing | [`design-raytracing.md`](design-raytracing.md) |
| §5 shader toolchain | [`toolchain-shaders.md`](toolchain-shaders.md) |
| §6 the quality-story cost | [`testability.md`](testability.md) |
| §7 migration | [`migration.md`](migration.md) |
| §8 phases, §9 effort | [`phases.md`](phases.md) |
| §11 decisions needed | [`open-decisions.md`](open-decisions.md) |

New citations should use the file path and drop the number.
