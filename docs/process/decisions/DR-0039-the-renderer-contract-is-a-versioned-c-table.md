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
> Amended 2026-12-11 by DR-0046: the contract is the seam for swapping renderers during development, offered to no one outside; a shipped game links one renderer.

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
- **Optional parts.** Picking, stats, capture, reload and present are found by name and
  version.
- **The frame.** `extract`, then `present`, once each.
- **Proof.** Each renderer passes `tests/renderer_conformance/`.
- **Asset names** (amended 2026-12-09, the owner, contract 2). `ENG_ASSET(kind,
  id)`: kind in the top 4 bits, the engine's id of that kind below. The host's
  `find_asset(kind, path)` resolves paths in cooked bytes (`engine-cooked`).
- **UI and poses** (amended 2026-12-10, the owner, contract 3). UI comes as
  libgui's triangle form in the packet; poses as the engine's bone palettes,
  read during extract: every renderer skins, none animates.
- **The editor** (amended 2026-12-11, the owner, contract 7). `set_world` between frames (Play, Stop); a UI
  samples a surface by an image id (`ui_surface_images`, WO-100's design): the editor's views are surfaces.
- **Ended UIs** (amended 2026-12-11, the owner, contract 8). `ended_uis` names the UIs that ended; a renderer
  frees what it keeps for one then, never on a frame without it (BUG-0301). Contract 9: `max_ui_count`.

The owner's answers to `renderer-contract.md` §6 (2026-11-30):
1. The renderer is named in `project.json` **per target, with a default**, as
   every provider kind already is (DR-0037).
2. **One renderer at a time** in v1.
3. The **editor runs on desktop renderers only**. A renderer says so with
   `CAP_EDITOR` and its manifest's `editor` capability, which must agree.

## Rejected
- **libgui's instance path; renderers evaluating clips** (2026-12-10): each
  port harder; each renderer re-implementing blending, and disagreeing.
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
