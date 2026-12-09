---
status: plan
id: WO-099
title: The bgfx renderer behind EngRendererProvider, as renderer #1, the same pixels
program: renderer
priority: P1
size: L
state: active
claimed: 2026-12-09
owner: claude
depends: [WO-075, WO-098]
contracts: [renderer-provider, renderer]
touches:
  - src/render/renderer.h
  - src/runtime/runtime_boot.cpp
  - src/render/renderer_interface.h
source: DR-0039; the renderer-contract plan §5 step 3 (removed 2026-12-08, in git history)
---
## Why
DR-0039 decided the contract, and only the null renderer implements it. The runtime still drives the bgfx renderer through `IRenderer`, which hands it the engine's bgfx-handle registries and asks for `homogeneousDepth`.

## Done when
- [ ] the runtime drives renderers through `EngRendererProvider` only: extract and present each frame, surfaces for the window and the scene and game targets, the null renderer when the project chooses `none`
- [ ] the bgfx renderer passes `tests/renderer_conformance/`, with a window given on CI machines that have a display
- [ ] the four GPU registries are the bgfx renderer's own, filled from acquired asset bytes (`acquire_asset`), and no engine header names a `gpu::` handle
- [ ] the same pixels: WO-098's golden images unchanged, and the 50 000-object fuzz scene's frame time within its budget
- [ ] `IRenderer` and the old `NullRenderer` removed, or what still needs them recorded here

## Contract
Nothing: a project choosing `none` gets `engRendererNoneProvider`, which draws nothing and keeps every rule, as now. `renderer` (the as-built `IRenderer`) ends; `renderer-provider` gets its first real implementation.

## Log
- 2026-12-09 slices 1 to 3 agreed with the owner; slice 4 (the runtime on the table, `IRenderer` gone, the editor's uses rewritten) waits to be asked again, beside WO-105.
- 2026-12-09 slice 1. `render/renderer_provider_kit.h` keeps the contract's rules once (thread, frame order, surfaces, checks, reasons); `none` is rewritten on it. `render/bgfx_renderer_provider.cpp` is `forward-bgfx`'s table: the bgfx `Renderer` on a windowless device, with registries and a world of its own; a bgfx target per surface (an RGBA8 texture, or a bgfx swap chain on a window); a view clears its surface or viewport, encoded; `capture` and `stats`. `renderer_conformance_bgfx_test` passes the suite, then reads clears back. Mutations caught: clear not encoded, viewport ignored, a second extract taken, the thread unchecked. Next: the forward passes into each surface's target, the world read through the C API (slice 2).
- 2026-12-09 slice 2. Each view is drawn by the bgfx renderer's own forward passes into its surface's targets (`Renderer::SurfaceTarget`, `renderToSurface`): HDR then the output encode, in the view's viewport (`RenderTarget` has an origin; the output pass encodes a rect), with its lens, clear and display. The engine's world is read through the C API at each extract into the provider's: Transforms, parents, Lights, and MeshRenderers of the built-in meshes. `checkScene` reads a lit cube back: its light's colour, its moves, its parent, its death and a viewport all seen. Mutations caught: parents, the dead kept, light colour, a stale transform, no built-in meshes, the source rect, the viewport origin, the clear not encoded, a no-clear view clearing. The world is mirrored whole each extract; the change streams come with slice 4. Next: meshes, materials and textures from acquired bytes (slice 3).
- 2026-12-09 slice 3. The owner chose kind bits in `EngAsset` and the host's `find_asset` (DR-0039 amended; contract 2; the suite checks both). assetlib parses from memory (`parseMesh`, `parseTexture`, `parseMaterial`); `render/cooked_upload.h` is the one build of a parsed mesh, texture or `.material`, shared by `AssetService` and forward-bgfx. forward-bgfx declares `engine-cooked`: each asset acquired, parsed, uploaded and released at once, textures shared by their users, remade when named in `reloaded_assets` (a texture remakes what holds it). `checkCookedAssets` draws a cooked cube with its texture, a `.material` override, a reloaded texture and a mesh reloaded as another kind. Mutations caught: a loading texture ignored, the texture's folder lost, the kind unchecked, texture and mesh reloads ignored, bytes kept, the override ignored, the embedded texture unresolved. Not drawn yet: skinned meshes, cooked LOD levels and grade LUTs (slice 4, with the engine's host).
- 2026-12-09 slice 4, the runtime half, part 1, as the owner chose: the engine's side built and tested, the boot not switched. The boot keeps `IRenderer` until WO-145 adds the `ui` part and poses, or a game would lose its UI and skinned characters. `runtime/renderer_host.h` is the engine's host: a mesh's bytes from the file it was loaded from, a material's from its `.material` (`AssetService::cookedMaterialPath`), anything else found by path with ids of its own; bytes kept while held, read again after; changes told through `reloaded()` and `fileChanged()`. `runtime/renderer_driver.h` makes the renderer and its surfaces, turns the primary camera into a view (`PrimaryCameraFinder::findView`, CameraLook included), and runs extract and present with debug lines and reloads. `renderer_driver_test` loads a cooked cube with `engLoadMesh` and draws it through forward-bgfx from the camera, then orthographic, moved, and with its texture's file changed; eight mutations caught. The colour-space rule moved to `render/texture_colour.h` (the architecture audit refused render reaching into runtime). For the switch: behind the table the engine must keep meshes on the CPU (`AssetService` uploads, and fails with no device); a camera's LUT is not handed on; a material made in code has no bytes, so it draws with the mesh's own.
- 2026-12-09 slice 4, switch prep, as the owner chose: the three gaps closed, so only WO-145 (`ui`, poses) stands before the boot moves. Meshes on the CPU: `cooked::buildMesh` takes `upload`, and `AssetService` uploads only with a device and `setUploads(true)`; otherwise a mesh keeps its bounds, ranges, materials and file and no buffers (a headless engine now loads cooked meshes, where it failed). The grade LUT: the driver finds the camera's resolved LUT through the host (kind OTHER), forward-bgfx parses and checks it (`cubeLutGradesDisplay`, now `core/cube_lut.h`'s, which `LutLibrary` shares) and reloads it. A material made in code: the host makes its `.material` bytes (`cooked::materialAsset`, `assetlib::serializeMaterial`; a bound texture goes as its fallback), wired once in `RendererHost::sourcesOf`. Nine mutations caught across `renderer_driver_test` and `renderer_conformance_bgfx_test`.
