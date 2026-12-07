---
status: as-built
contract: renderer
kind: interface
state: provisional
owner: src/render
header: src/render/renderer_interface.h
implementations:
  - real: src/render/renderer.h
  - null: src/render/renderer_null.h
tests:
  - tests/null_renderer_test.cpp
  - tests/render_golden_test.cpp
covers:
  - src/render/renderer_interface.h
verified: 2026-12-07
---

# renderer — what the runtime asks of a renderer

> Superseded in shape by `renderer-provider.md` (DR-0039): a C table that names
> no GPU API. This one stays in use for the bgfx renderer until it moves behind
> that table (`renderer-contract.md` §5 step 3).

`IRenderer`: scene/game/backbuffer rendering, render targets, display
transforms, diagnostics. `Renderer` is the bgfx implementation; `NullRenderer`
is what a headless host gets.

## Nothing
`NullRenderer` does nothing, correctly: every call is valid, draws nothing and
reports "nothing" (empty diagnostics). It replaced scattered `if (!headless)`
guards, one of which had shipped a ~480 KB/s leak on dedicated servers — callers
never ask whether a GPU exists.

## Ownership
Not yet written.

## Threading
Not yet written.

## Timing
- `setTransientReserve()` is read once, at `init()`: the floor of the device's
  transient vertex and index pools, which grow past it on demand (WO-062). A
  call after `init()` changes nothing. The runtime makes it before `init()`
  when the host names a floor (`EngineConfig::transientVbReserve/IbReserve`);
  otherwise the renderer keeps a game's floor. `NullRenderer` ignores it.
- `readPixels()` never blocks: `ENG_NOT_READY` until the view was presented and
  while its copy is on the GPU; ask again after `frame()` (WO-098).
- `setGameViewSize()` and `setScreenUiOnGameView()` are latched: the game
  target is remade at the next `renderGameView()` once its size changed (0 x 0
  follows the scene's), and the screen UI goes over it from the next
  `frame()`. `readPixels(Game)` is the game target's size, with the UI on it.
  Both default to nothing on the interface; `NullRenderer` keeps the defaults.
- The rest is not yet written.

## Errors
- `init()` returns false when the renderer cannot start, and `initError()` then
  says why, by name (WO-089): no backend in the project's order created a
  device (each one tried, and why not), or the device lacks a capability the
  renderer's manifest lists under `device.needs`. The runtime reports that text
  as its boot error. A renderer that does not say gets a generic message.
- A capability listed under `device.fallbacks` never fails `init()`: the
  renderer logs that it is using its fallback (`core/device_select.h`).
- `readPixels()` returns the `capture` part's results (`eng_renderer.h`); the
  backbuffer, and `NullRenderer`, are `ENG_ERROR_UNSUPPORTED`.
- The rest is not yet written.
