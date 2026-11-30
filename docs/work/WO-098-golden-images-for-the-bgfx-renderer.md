---
status: plan
id: WO-098
title: Golden images of the bgfx renderer, read back through the contract's capture shape, before it moves
program: renderer
priority: P1
size: M
state: todo
depends: [WO-075]
contracts: [renderer-provider]
touches:
  - src/render/renderer.h
  - src/render/renderer/targets.cpp
  - tests/CMakeLists.txt
source: docs/plans/editor-viewport-study.md §6 (2026-11-30)
---
## Why
`renderer-contract.md` §5 step 3 proves the bgfx renderer's move behind `EngRendererProvider` by "the same pixels (the existing golden images…)". There are none: no test reads pixels back, and nothing in the tree calls a GPU readback. Without them the move (WO-099) can only be checked by looking.

## Done when
- [ ] the bgfx renderer reads an offscreen frame back as 8-bit sRGB RGBA, rows top first, with the `capture` part's rules (`ENG_NOT_READY` until presented, `BUFFER_TOO_SMALL` with the size), so WO-099 only re-wires it
- [ ] a few small scenes rendered offscreen and compared with committed images within a stated tolerance, on the CI machines that have a GPU; skipped by name on those without one
- [ ] a deliberate break (a changed tone mapper, a dropped light) fails the comparison, and the failure writes the image and its difference beside the test's output

## Contract
Nothing: an addition to the bgfx renderer, used by tests only.
