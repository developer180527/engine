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
  - tests/renderer_driver_test.cpp
  - tests/renderer_kit_test.cpp
covers:
  - include/eng/eng_renderer.h
  - src/render/renderer_provider_kit.h
  - src/render/null_renderer_provider.cpp
  - src/render/bgfx_renderer_provider.cpp
  - tests/renderer_conformance/
verified: 2026-12-15
---

# renderer-provider — any renderer, behind a C table

`EngRendererProvider`: the table a renderer implements (DR-0039), naming no graphics API, GPU handle or mesh layout.
It reads the world through the C API during `extract` only (a renderer keeping a copy reads what changed: a
`core.Transform` stream also tells a new parent), gets the packet every renderer shares, acquires cooked bytes for
its profile, and draws into surfaces the engine gives. It replaces `IRenderer`'s shape (`renderer.md`): a game's
window (the C API's, `engine_host`'s) and the libgui editor are drawn through it; the ImGui editor keeps `IRenderer` (WO-106).
The kit, `src/render/renderer_provider_kit.h`, keeps the shared rules. The contract changes with
`ENG_RENDERER_CONTRACT_VERSION`: the seam for swapping renderers in development, promised to no one (DR-0046).
`tests/renderer_conformance/` plays the engine's side on the C API alone; every renderer passes it. Given a window (`native_window`), it draws 30 frames into it, resizes it and draws again, turns vsync off and on through `"present"`, and destroys it with frames going on offscreen; CI's Linux x64 GCC leg gives forward-bgfx one under Xvfb, where its absence fails (`ENGINE_CONFORMANCE_WINDOW=require`).

## Nothing
`engRendererNoneProvider()` ("none") draws nothing and keeps every rule: it refuses what a real renderer refuses,
reads and acquires nothing, reports `presented` false (the engine paces itself), offers only `stats`, all zero.

## Ownership
- The table and every optional part's table are static, never freed.
- The engine owns the world, the windows, the packet and the assets' bytes.
- The renderer owns what it uploads, and releases every acquire by `destroy`.
- A packet and its arrays live during that `extract` only, `create`'s desc during `create` (the header has each).
- Acquired bytes stay as they were, reloaded or deleted, until released. A missing asset never fails a frame.

## Assets and surfaces
`ENG_ASSET(kind, id)` (contract 2); `find_asset` resolves a path. The engine's host and frame:
`runtime/renderer_host.h`, `renderer_driver.h`; a `none` project's frame goes to `engRendererNoneProvider` there. A
surface's value is never reused; `destroy` frees every surface still alive. forward-bgfx's `config_json` is
`{"shadow_resolution": 256 to 8192}` (else refused), composed from project.json's `graphics` until a project names a
block per renderer.

## UI, poses, surfaces as textures, HDR
`CAP_UI`: the packet's `uis` (libgui's triangle form) over each surface after its views, else over `clear_color`.
Skinned meshes in `get_pose`'s palette, else bind pose. `CAP_SURFACE_TEXTURE`: a material's texture
`engine://surface/<id>` is that offscreen surface's last picture, sRGB (a world panel's UI on a mesh).
`CAP_HDR_OUTPUT`: an `ENG_SURFACE_F_HDR` window is extended linear sRGB to each view's `output_headroom`, its UI
linear; made or refused.

## The editor (contract 7)
`set_world` between frames: another world read from the next extract (Play's, then Stop's); the old one's streams end
in the call, uploads and surfaces stay. `CAP_EDITOR` (the editor runs only with it, and it comes with `CAP_UI`): `EDITOR_VIEWPORT` surfaces,
offscreen; `ui_surface_images` shows one as a UI image after the views and earlier UIs, black before any; a UI showing
what it draws over is refused (the driver lists UIs over shown surfaces first). `CAP_DEBUG_DRAW`: lines in every view.
Contract 8: what a renderer keeps for a UI goes when `ended_uis` names it, never on a frame without it (BUG-0301).
Contract 9: the table's `max_ui_count` (CAP_UI) caps a packet's UIs; the editor's tool windows are what it leaves.

## Present
The optional part `"present"` 1: `set_vsync` for every window the renderer presents to, from the next frame; a
renderer starts waiting for the display, and one without the part always does. The engine passes on
`EngineRuntime::setVsync` (project.json's `graphics.vsync`, the editor's Play) and asks it again of a renderer that
attaches later. forward-bgfx makes its window swap chains again, as a resize does (`frame_pacing_window_test`).

## Threading
Every call is on the frame thread (`create`'s); any other thread gets `ENG_ERROR_WRONG_THREAD` and changes nothing,
`destroy` included. A renderer's own threads never block the frame thread past `extract`, nor touch the world.

## Timing
Once a frame: `extract` after the frame's simulation steps, then `present`. Exactly one present follows each extract;
anything else is `ENG_ERROR_REFUSED`, and a refused call does not advance the order. A failed `extract` is no frame;
a `present` that fails for any other reason than a bad argument, the order or the thread drops its frame.
`acquire_asset` never blocks (`ENG_NOT_READY`: ask again next frame); picking may answer a frame late.

## Errors
- Every fallible call returns an `EngResult`. A struct that is too small, a reserved field that is not zero, or an
  unknown flag is `ENG_ERROR_INVALID_ARGUMENT`; a destroyed surface is `ENG_ERROR_STALE_HANDLE`; a surface kind the
  caps lack is `ENG_ERROR_UNSUPPORTED`.
- Each failure (but WRONG_THREAD) leaves a reason, by name, in `last_error`. A failed `create` writes its reason into
  the buffer it was given, and leaves no object.
- A `contract_version` the renderer was not built for is `ENG_ERROR_ABI_MISMATCH`, naming both versions.
- `ENG_ERROR_DEVICE_LOST` is final (the kit latches it): every later call but `destroy` returns it; the engine falls
  back to the null renderer, saying so, or stops. No exception leaves a call (the kit's barrier: `OUT_OF_MEMORY` or
  `INTERNAL`); a refused resize keeps the old size (`renderer_kit_test`).
