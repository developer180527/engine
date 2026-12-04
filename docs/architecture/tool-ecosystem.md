---
status: decided
covers:
  - src/tools/
  - src/editor/panels/
  - include/engine/addon_protocol.h
---
# The Tool Ecosystem — what the editor is for, and what it is not

**Where a capability lives: inside the editor, or in its own program reached
through a contract.**

This is [`extension-model.md`](extension-model.md) extended past the runtime.
That document answers *how code attaches to the engine*; this one answers *how
TOOLS attach to the pipeline*, and it leans on the tier that document already
defined and did not build:

> | | **Add-on** *(batch v1 built)* |
> |---|---|
> | Linkage | separate **process** |
> | Boundary | IPC |
> | A crash takes down | only itself |
> | For | **tools** |
>
> **The process boundary is affordable exactly where the frame boundary is not.**

> **What exists today.** Fourteen separate tools (§5), an editor that already
> holds the line (§5), and a cooked-asset pipeline that already makes the seat
> rule work (§4). The Add-on protocol now exists for the **batch** direction —
> `include/engine/addon_protocol.h`, spoken by `engine_module_probe` and
> `engine_build` (§5) — and each conversion found a real defect: a forgeable
> output channel in the first, and twelve defects-in-the-shipped-package that
> exited 0 in the second.
> What does NOT exist is **live link**, the direction where a running tool pushes
> into a running editor, and §10 says why that is a separate protocol rather than
> a missing half of this one. Every other tool still speaks its own
> argv-and-stdout contract; §6 says what to do about that and why it is not
> urgent.

---

## 1. The rule

> **Authoring lives outside. Tuning and viewing live inside.**

Three tests, in the order they are useful.

### Test 1 — the iteration loop

> *Can you judge the result without the game running?*

- A texture is judged by looking at it. **Outside.**
- Whether a footstep fires at the right moment while sprinting downhill can only
  be judged with the game running, the animation blending and the audio mixing.
  **Inside.**

This is the load-bearing test, and it is not about how specialised a tool is. It
is about whether the *other systems* have to be live for the answer to exist.

### Test 2 — source of truth

> *Exactly one tool may own each datum.*

If the editor can edit animation curves and Blender can too, there are two
sources of truth, and no amount of merge tooling makes that recoverable. The
editor may **reference** and **override**; it may not **author** what another tool
owns.

This is the rule that decides whether a pipeline is still working in year three.

### Test 3 — authoring or parameterisation?

Unreal's one genuinely excellent boundary: a material **graph** versus a material
**instance**.

- The graph creates and destroys structure. That is authoring.
- The instance sets exposed numbers on a graph someone else fixed. That is
  tuning — and it must be inside, because you tune against your own lighting.

When a domain feels like it belongs in both places, this is usually why: it has
an authoring half and a parameter half, and only the second one was ever wanted
inside.

---

## 2. Where each domain lands

| Domain | Outside — authoring | Inside — tuning and viewing |
|---|---|---|
| Code | the editor you already use: VS Code, Rider, Vim | binding scripts to entities, hot reload, live inspection, error surfacing |
| Textures | painting, masks, channel packing | which texture fills a material slot; exposed parameters; budget and format target |
| Meshes | modelling, UVs, LOD authoring | placement, LOD thresholds, collision assignment |
| Animation | keyframes, rigs, skinning | state machines, blend weights, how it answers input |
| Audio | waveform editing, mastering, bank authoring | spatial placement, in-scene mix, trigger wiring |
| VFX | node graphs, simulation | emitter placement, budgets, LOD |
| Scene | — | **the editor authors this.** Composition is its own data |

Every right-hand column shares one property: it only means anything with the
other systems live. That is not a coincidence — it is Test 1 restated.

Note the last row. The editor is not *only* a viewer. It **authors the
composition** — which entity exists, where, with what components and what
parameters. That is the editor's own domain and no external tool owns it.

---

## 3. What the editor owns

> **The editor owns the composed, running game. Everything upstream of that is
> somebody else's tool, reached through a contract.**

Concretely, five jobs and no sixth:

1. **Compose** — the scene: entities, hierarchy, components, references.
2. **Configure** — project settings, input bindings, budgets, target platforms.
3. **Tune** — parameters on assets someone else authored.
4. **Test** — play, profile, inspect, A/B.
5. **Export** — cook, package, ship.

Anything that is not one of those five is a candidate for its own program. That
is the whole test, and it is short on purpose: a rule nobody can recite does not
get applied when it matters.

---

## 9. The rules, in one place

- **Authoring outside. Tuning and viewing inside.**
- **The editor owns the composed, running game** — compose, configure, tune,
  test, export. There is no sixth job.
- **Exactly one tool owns each datum.** The editor references and overrides; it
  does not author what another tool owns.
- **Opening, viewing and building a project never requires an authoring tool.**
- **Every domain gets a viewer in the editor.** A viewer is not an editor.
- **A tool's CLI is an ABI** — versioned, documented, tested from outside.
- **Every tool is headlessly drivable.** If only a human can run it, it is
  unverified.
- **The DDC is the orchestration substrate.** Do not build a second one.
- **Staleness is a registry question**, answerable without the tool present.
- **The editor is sufficient for a plain complete game.** Specialist tools raise
  the ceiling, never the floor.

---

## 10. Open questions

Recorded rather than answered, because guessing at them would be worse than
leaving them visible.

- ~~**Does the Add-on protocol carry structured data, or only paths?**~~
  **Answered by scoping, not by choosing.** v1 is the batch direction: argv in, a
  framed result file out, records as `KEY value` lines. Live link is a different
  protocol in a different document, because a persistent connection with
  incremental state shares nothing with a request/response frame. What remains
  open is narrower and better: **the record vocabulary is deliberately unfixed.**
  `CONSUMES` and `PRODUCES` are free-form tokens, and an asset-type ontology is a
  thing to extract from three working Add-ons rather than invent for the first —
  a wrong one here would be copied by everything after it.
- **Who launches whom?** The editor invoking tools is obvious. A tool wanting to
  push into a *running* editor is the live-link direction and needs a discovery
  mechanism the editor does not have.
- **Where do tool manifests live** — in the project, next to the engine, or in a
  user profile? A studio wants the first, a solo developer the third.
- **Does the editor ever bundle a minimal authoring tool** for the "plain
  complete game" floor, and if so how is it stopped from growing into the second
  texture painter this document exists to prevent?
