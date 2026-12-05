---
status: plan
id: WO-098
title: Golden images of the bgfx renderer, read back through the contract's capture shape, before it moves
program: renderer
priority: P1
size: M
state: done
done: 2026-12-05
evidence: CI run 47533963086 (e76aa1c), render_golden_test Passed, not Skipped, on every leg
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
- [x] the bgfx renderer reads an offscreen frame back as 8-bit sRGB RGBA, rows top first, with the `capture` part's rules (`ENG_NOT_READY` until presented, `BUFFER_TOO_SMALL` with the size), so WO-099 only re-wires it
- [x] a few small scenes rendered offscreen and compared with committed images within a stated tolerance, on the CI machines that have a GPU; skipped by name on those without one
- [x] a deliberate break (a changed tone mapper, a dropped light) fails the comparison, and the failure writes the image and its difference beside the test's output

## Contract
Nothing: an addition to the bgfx renderer, used by tests only.

## Log
- 2026-12-05: `Renderer::readPixels` (on `IRenderer`; `NullRenderer` says `ENG_ERROR_UNSUPPORTED`) copies the Scene or Game view's display target on view 193 and hands it over a few frames later, with the `capture` part's results; the backbuffer is `ENG_ERROR_UNSUPPORTED`. `setOffscreen()` makes the device with no window. `render_golden_test`: three 256x256 scenes (a shadowed cube, a warm point light, a spot cone), goldens recorded on Metal (M4 Pro), identical over three runs; no device is exit 77, skipped by name. The breaks (no tone mapper; the key light dropped) fail every scene, 65-100% of pixels wrong, and write `<scene>.got.png` and `.diff.png` in the build directory. Reading the code caught a stale hand-over (an old copy returned after a new frame was presented); the test now fails on it ("the previous scene's picture"). Found on the way: bgfx's Metal backend popped a debug group on a null encoder after a final blit (UBSan, Debug only; the libgui conformance test hit it too): BUG-0216, patched. Every Linux CI leg now installs lavapipe so the comparison runs there on Vulkan; whether Windows (WARP) and macOS runners get a device is for the first CI run to say. Open: box 2, the CI legs.
- 2026-12-05: CI run 47533963086 compared the goldens on every leg, none skipped: macOS (Metal), Linux x64 and arm64 and both sanitizers (Vulkan on lavapipe), Windows x64 and arm64 (Direct3D on WARP). Exit 77 is ctest's Skipped, so Passed is a comparison. Done.
