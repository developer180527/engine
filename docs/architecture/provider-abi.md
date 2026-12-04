---
status: plan
covers:
  - include/engine/
---
# Replaceable subsystems: the provider ABI contract

> **Status (2026-11-30): two providers live behind seam B.** Audio runs through
> `EngineAudioProviderV1` (miniaudio behind it), and physics through
> `EnginePhysicsProviderV1` (Jolt and the null provider behind it; DR-0038,
> WO-074), each with a conformance suite and a frozen contract. The renderer is
> §7 step 5. This document is the contract every provider ABI follows, the shape
> each subsystem's seam has to take, and the two rules that stop a seam from
> rotting. §0 is the finding as it was made, before either moved.

## 2. The contract — eight rules, each a refusal

Derived from `EngineAudioProviderV1`, generalised. A new provider ABI that breaks
any of these is not a variation, it is a mistake we have already made.

1. **The provider owns its resource, its threads and its schedule.** Never "the
   engine calls you to fill a buffer" — that puts the ABI *inside* the hot loop and
   makes allocation, locking and unwinding rules a joint problem across a boundary.
2. **Every bulk call takes `(ptr, count, stride)`.** The stride is not optional
   politeness: without it, adding a field to a row silently misaligns every read in
   every provider already compiled, because the provider indexes with *its own*
   struct definition. Vulkan and D3D12 both pass strides for this reason. Providers
   must walk by the given stride, never by `sizeof`, and ignore trailing bytes they
   do not recognise.
3. **Send only what CHANGED.** Audio sends rows for emitters that moved; physics
   returns transforms for bodies that are awake. A 5 000-body scene with 200 awake
   costs 200 rows. This single rule is worth more than every micro-optimisation in
   the ABI put together.
4. **Handles, never pointers.** Opaque `uint64_t`, zero always means "none", so a
   zero-initialised struct is valid. The provider's internals stay its own and a
   stale handle is a rejected lookup rather than a crash.
5. **Data, not callbacks**, for anything the provider consumes on its own schedule.
   Acoustic geometry and collision meshes are handed over as arrays the provider
   copies during the call. A callback would invert the threading (its workers, not
   ours), run at the wrong rate, and couple the two lifetimes.
6. **Fixed-width types only.** No `bool`, no `size_t`, no plain `enum`, no C++
   types. `structSize` on every struct that is passed by pointer; append-only;
   layout frozen by `static_assert` on both sizes and offsets. No exception or
   panic may escape — a Rust provider uses `panic = "abort"` or `catch_unwind` at
   every entry.
7. **"Unsupported" is a normal answer.** `E_UNSUPPORTED` from a provider that does
   no acoustic propagation, no soft bodies, no whatever, must leave the engine
   working with that feature simply absent. This is what makes a *minimal* provider
   legal, and a minimal provider is what a studio actually writes first.
8. **One escape hatch: `setParam(objectId, nameHash, value)`.** The engine never
   interprets `nameHash`; it forwards. This is what stops the interface growing a
   function per vendor feature — a Wwise RTPC, an HRTF dataset toggle, a solver
   iteration count. **The test before adding any function: could an FMOD or Wwise
   (or PhysX, or Havok) adapter implement it?** If not, it describes our
   implementation rather than the domain.
9. **No global environment, and no other provider.** A provider's create call
   receives one context struct: host services, log, allocator tags, jobs, and
   the surface if it draws. It reaches nothing else. It never includes or links
   another provider. Anything that crosses providers, such as physics debug
   shapes reaching the screen, goes through a service the engine owns. CryEngine's
   `gEnv` shows how a global environment couples every module to every other.
   (`provider-selection.md` §6, WO-087.)

How a provider is declared, chosen per platform and linked is
`provider-selection.md` (DR-0037). This document is
only the shape of the interface.

## 3. The two rules that stop a seam from rotting

This repo already has the cautionary example. `IRenderPipeline` is a real swap
point with **one implementation**, and `RenderContext` hands pipelines
`bgfx::TextureHandle` and `bgfx::ViewId` — so a second implementation cannot exist
without leaking bgfx into it. The seam was never exercised, so it decayed into
decoration. An ABI nobody crosses is a comment.

**Rule 1: the default implementation must go through the ABI.** miniaudio does not
get to be a C++ plugin holding `ma_engine` while the provider ABI sits beside it
unused. It becomes `engine_audio_miniaudio`, a provider like any other, loaded
through `ENGINE_AUDIO_PROVIDER_ENTRY`. If the first-party implementation does not
need the seam, the seam is wrong, and we will find that out on day one instead of
when a studio reports it.

**Rule 2: every provider ABI ships an executable specification.**
`tests/audio_conformance` is a Rust crate that hand-transcribes the C header,
implements a reference provider, and holds any provider to the contract — including
hostile input, stale handles, and a deliberately wider row stride. Rust matters:
it proves the ABI is implementable **from the C declarations alone**, which is the
actual claim being made when we tell a studio they can write a provider in any
language. A C++-only conformance test would prove nothing of the sort.

Both rules have a corollary that is also a measurement: **A/B the default provider
against itself.** Build it statically linked and direct, then through the ABI as a
dylib, run the same scene, compare. That is the only honest answer to "does the seam
cost anything", and this repo already decides things that way (SDL3 vs GLFW,
scalar vs NEON, one thread vs two). Until that number exists, "without nuking
performance" is an aspiration.

## 5. What must NOT be replaceable, and why saying so is part of the answer

If everything is a provider, there is no engine — just a launcher with opinions
about file formats. The line I would draw:

- **The ECS is the engine.** Entities, components and the scene graph are the shared
  vocabulary every seam is expressed in. Making it swappable makes every ABI
  parameterised over an unknown data model.
- **The asset and cook pipeline is the engine.** The DDC, content addressing,
  dependency invalidation. A provider can consume cooked bytes; it does not get to
  redefine what cooking means.
- **The frame's phase order is the engine.** Somebody has to decide that physics
  steps before animation reads transforms.

And a cost worth stating plainly, because it is charged every week rather than
once: **every provider seam slows feature velocity.** A new capability must either
be expressible in the ABI, or become provider-specific, or force a version bump.
Three seams is a tax on every future feature. That is the price of no lock-in and
it is worth paying — but it should be paid deliberately, on the subsystems where a
studio genuinely has an existing investment (audio middleware, a licensed physics
engine, an in-house renderer), not on everything.
