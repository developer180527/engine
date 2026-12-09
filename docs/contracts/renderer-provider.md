---
status: as-built
contract: renderer-provider
kind: c-abi
state: provisional
owner: include/eng
header: include/eng/eng_renderer.h
implementations:
  - null: src/render/null_renderer_provider.cpp#engRendererNoneProvider
  - forward-bgfx: src/render/bgfx_renderer_provider.cpp#engRendererForwardBgfxProvider
tests:
  - tests/renderer_conformance_test.cpp
  - tests/renderer_conformance_bgfx_test.cpp
covers:
  - include/eng/eng_renderer.h
  - src/render/renderer_provider_kit.h
  - src/render/null_renderer_provider.cpp
  - src/render/bgfx_renderer_provider.cpp
  - tests/renderer_conformance/
verified: 2026-12-09
---

# renderer-provider — any renderer, behind a C table

`EngRendererProvider`: the table a renderer implements (DR-0039). It names no
graphics API, no GPU handle and no mesh layout. The renderer reads the world
through the C API, only during `extract`, and never writes it. It gets the frame
packet the engine shares with every renderer (views, display transform, time,
debug lines), and acquires assets as cooked bytes for its own profile. It draws
into surfaces the engine gives.

It replaces the shape of `IRenderer` (`renderer.md`), which is the bgfx
renderer's own and stays in use until that renderer moves behind this table
(WO-099). The null renderer implements it, and `forward-bgfx` draws the world
through its forward passes, from acquired bytes. The rules every renderer
keeps the same way are `src/render/renderer_provider_kit.h`'s, shared. It stays provisional, changing with `ENG_RENDERER_CONTRACT_VERSION`, until
three renderers have held it.

`tests/renderer_conformance/` is the suite every renderer passes. It plays the
engine's side using the C API alone, so a renderer in its own repository runs it
unchanged. `renderer_conformance_test` runs it on the null renderer, with the
engine's simulation hash added to the read-only check.

## Nothing
`engRendererNoneProvider()` ("none") draws nothing, and keeps every rule:
- it refuses what a real renderer refuses (stale surfaces, bad packets, the
  wrong thread, frames out of order), so code tested against it is not
  surprised later;
- it reads nothing from the world and acquires no asset;
- `present` reports `presented` false, so the engine paces the frame itself;
- it offers `stats` (all zero), and no picking, capture or reload.

A renderer without `CAP_EDITOR` refuses editor-viewport surfaces with
`ENG_ERROR_UNSUPPORTED`; the editor runs only on renderers that have it.

## Ownership
- The table and every optional part's table are static, never freed.
- The engine owns the world, the surfaces' windows, the frame packet and the
  assets' bytes.
- The renderer owns everything it uploads. It holds an asset's bytes from
  `acquire_asset` until `release_asset`, and releases all of them by
  `destroy` (the suite checks).
- A packet and its arrays are valid during that `extract` only, and `create`'s
  desc and strings during `create` only. The header lists how long every
  pointer lasts.
- An asset's bytes stay as they were until every acquire of it is released,
  even when it is reloaded or deleted. A missing asset never fails a frame.

## Assets
An `EngAsset` is `ENG_ASSET(kind, id)`: a mesh's is its own id (DR-0039,
contract 2). The host's `find_asset` resolves a path in cooked bytes without
acquiring. Bytes of another kind or profile are refused as missing.
`engine-cooked` is assetlib's formats; a mesh's textures sit beside it. The
engine's host and frame are `runtime/renderer_host.h` and `renderer_driver.h`.
- A surface's value is never reused while the renderer lives.
- `destroy` frees every surface still alive.

## Threading
Every call is on the frame thread, the thread that called `create`; any other
thread gets `ENG_ERROR_WRONG_THREAD` and changes nothing, `last_error`'s text
and `destroy` included. A renderer may run its own threads or
the engine's jobs, but never blocks the frame thread past `extract`. It may
call into the world only during `extract`, on the frame thread.

## Timing
Once a frame: `extract` after the frame's simulation steps, then `present`.
Exactly one present follows each extract; anything else is
`ENG_ERROR_REFUSED`, and a refused call does not advance the order. A failed
`extract` is no frame; a `present` that fails for any other reason than a bad
argument, the order or the thread drops its frame.
`acquire_asset` never blocks: `ENG_NOT_READY` means ask again next frame.
Picking may answer a frame late (`ENG_NOT_READY`).

## Errors
- Every fallible call returns an `EngResult`. A struct that is too small, a
  reserved field that is not zero, or an unknown flag is
  `ENG_ERROR_INVALID_ARGUMENT`; a destroyed surface is
  `ENG_ERROR_STALE_HANDLE`; a surface kind the caps lack is
  `ENG_ERROR_UNSUPPORTED`.
- Each failure (but WRONG_THREAD) leaves a reason, by name, in `last_error`. A failed `create`
  writes its reason into the buffer it was given, and leaves no object.
- A `contract_version` the renderer was not built for is
  `ENG_ERROR_ABI_MISMATCH`, naming both versions.
- `ENG_ERROR_DEVICE_LOST` is final: every later call but `destroy` returns it.
  The engine destroys the renderer, then falls back to the null renderer and
  says so, or stops. The suite cannot force a device loss, so this rule is
  checked in each real renderer's own tests.
