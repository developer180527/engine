---
status: plan
id: WO-075
title: The renderer contract as headers, with a conformance suite the null renderer passes first
program: renderer
priority: P1
rank: 7
size: M
state: active
depends: [WO-073]
contracts: [renderer]
touches:
  - include/eng/eng_renderer.h
  - src/render/null_renderer_provider.cpp
  - src/render/null_renderer_provider.h
  - src/runtime/renderer-none.provider.json
  - tests/renderer_conformance/renderer_conformance.h
  - tests/renderer_conformance/renderer_conformance.cpp
  - tests/renderer_conformance_test.cpp
  - tests/eng_header_check.c
source: docs/plans/renderer-contract.md §5 steps 1-2; roadmap §2.8
---
## Why
`IRenderer` is shaped like bgfx (it takes the engine's bgfx-handle registries, asks for `homogeneousDepth`, returns `gpu::TextureHandle`s), and `runtime_boot.cpp` picks a renderer in code. The librhi renderer and a web renderer both need a contract that names no GPU API; it should be written and proven before either is built on it.

## Done when
- [x] a decision record superseding `IRenderer`'s shape (not DR-0006), after the owner answers `renderer-contract.md` §6 (2026-11-30: DR-0039; per target with a default, one renderer at a time, the editor on desktop renderers only, and C rather than the plan's C++)
- [x] the contract as headers: selection and capabilities, input as the read-only world plus the change stream (WO-072), CPU assets in the engine and GPU residency in the renderer, surfaces from the engine, optional parts by query, frame and error rules (2026-11-30: `include/eng/eng_renderer.h`, contract `renderer-provider`)
- [x] a conformance suite every renderer must pass, and the null renderer passes it (2026-11-30: `tests/renderer_conformance/`, on the C API alone; `renderer_conformance_test`, three breaks caught)
- [x] the renderer chosen by name in `project.json` through the provider registry (WO-076), refused by name when unknown (already so: WO-076 and WO-086; `provider_resolve_test` refuses an undeclared name, listing the declared ones, and a renderer on a target it was not built for)
- [ ] the editor-viewport question (how a renderer's output reaches the editor's UI across APIs) settled by a short study before the bgfx renderer moves

## Contract
Nothing: the bgfx renderer keeps running behind `IRenderer` until it moves behind the contract (`renderer-contract.md` §5 step 3, a later order).

## Log
- 2026-11-30 — **Part 1: the decision, the header, the null renderer, the suite.**
  - **Owner's answers** (§6 and one more). Per target with a default (as
    DR-0037 already resolves every kind), one renderer at a time, the editor
    on desktop renderers only. And the language: the plan said a C++ source
    contract, but it predates DR-0028; the owner chose a versioned C table,
    provisional, so DR-0006 (no frozen renderer ABI) stands. DR-0039.
  - **The header** (`include/eng/eng_renderer.h`). The table, caps, surfaces
    the engine gives, a frame packet whose views are camera lenses (the
    renderer builds its projection in its own depth convention, which is
    where `homogeneousDepth` goes), assets as acquired bytes for the
    renderer's cook profiles, optional parts by name and version (picking,
    stats, capture, reload), and the rules: the frame thread, extract then
    present once each, stale surfaces, reasons by name, a final DEVICE_LOST.
    Strict C99 and `-Wpadded` clean (`eng_header_check`).
  - **The null renderer** (`engRendererNoneProvider`) keeps every rule and
    draws nothing. It sits beside `NullRenderer`, which the runtime still
    uses through `IRenderer`. Nothing in the runtime changes until the bgfx
    renderer moves (§5 step 3).
  - **The suite** plays the engine's side on the C API alone, so a renderer
    in its own repository runs it unchanged. Ten sections, ~90 checks. The
    table must agree with its manifest: a server flavour means HEADLESS, a
    display need means WINDOW, and the manifest's `editor` capability means
    CAP_EDITOR. Read-only is checked across thirty frames by the bytes of
    every component it placed, the entity count, and the engine's simulation
    hash.
  - **Breaks caught.** Accepting a destroyed surface in a view (3 checks
    red); no thread check (2 red); a write to the camera's Transform inside
    one extract (the bytes and the simulation hash both red).
  - **Left:** the editor-viewport study, which is part 2.
