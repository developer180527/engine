---
status: decided
id: DR-0039
title: The renderer contract is a versioned C table that names no GPU API
date: 2026-11-30
source:
  - archive:docs/plans/renderer-contract.md
  - archive:docs/work/WO-075-renderer-contract-headers.md
---

## Decided
A renderer implements `EngRendererProvider` (`include/eng/eng_renderer.h`). It is
a C table with a contract version and is provisional. This replaces the shape of
`IRenderer` for every renderer after the bgfx one, and for that one when it moves.
The contract names no graphics API, GPU handle, mesh layout or render pass.

- **Input.** The renderer reads the world through the C API (`eng_world.h`,
  change streams included), only during `extract`, and never writes it. It also
  gets a frame packet: views as camera lenses (each renderer builds its own
  projection, in its own depth convention), the display transform, time and
  interpolation, debug lines, and the assets reloaded since the last packet.
- **Assets.** The engine keeps cooked CPU bytes; the renderer acquires the bytes
  cooked for the profiles it declares, and owns what it uploads.
- **Output.** The engine gives surfaces: windows, offscreen targets, and editor
  viewports for renderers with `CAP_EDITOR`.
- **Optional parts.** Picking, stats, capture and reload are found by name and
  version.
- **The frame.** `extract`, then `present`, once each.
- **Proof.** Each renderer passes `tests/renderer_conformance/`.
- **Asset names** (amended 2026-12-09, the owner, contract 2). An `EngAsset`
  names its kind in its top 4 bits, the engine's id among that kind in the
  rest (`ENG_ASSET(kind, id)`; a mesh's is its own id): mesh, material and
  texture ids overlap. The host's `find_asset(kind, path)` resolves what cooked
  bytes name by path. assetlib's formats are the profile `engine-cooked`.

The owner's answers to `renderer-contract.md` §6 (2026-11-30):
1. The renderer is named in `project.json` **per target, with a default**, as
   every provider kind already is (DR-0037).
2. **One renderer at a time** in v1.
3. The **editor runs on desktop renderers only**. A renderer says so with
   `CAP_EDITOR` and its manifest's `editor` capability, which must agree.

## Rejected
- **One asset id space** (2026-12-09), `EngMeshRenderer`'s ids becoming asset
  ids and the cooker writing ids for paths. Cleaner, but it changes what the
  components mean (a kit ABI revision) and the cooker's output, for what the
  kind bits already give.
- **A C++ source contract (an abstract class compiled with the engine)**, which
  the plan proposed on 2026-10-25. It came before DR-0028 made one C API the only
  public boundary. It would need a world view of its own to keep flecs out
  (DR-0029), and a renderer in its own repository would have to compile engine
  sources. Physics and audio are already C tables.
- **Keeping `IRenderer`'s shape and generalising it.** It hands the renderer the
  engine's bgfx-handle registries and asks it for `homogeneousDepth` and
  `gpu::TextureHandle`s. That is one renderer's shape, not a contract.
- **Two renderers at once, and the editor on every renderer**, for v1. Nothing in
  the table rules either out later.

## Why
The owner (2026-11-30): C, versioned, not frozen. DR-0006 still stands: this is
not a frozen binary ABI. Renderers are linked into the engine and registered from
the build's list, and the table may change with its version until three
renderers have held it. A C table is what lets the librhi renderer and a web
renderer live in their own repositories, which the plan already assumed. It also
lets one conformance suite, on the C API alone, check them all.

## What would reverse it
A renderer that cannot be written against a read-only world and a frame packet,
for example one that needs a write-back into the world inside the frame. Picking
and readback are answers it returns, not writes, and are already covered.
