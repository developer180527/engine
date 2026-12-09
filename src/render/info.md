---
status: as-built
tier: working
verified: 2026-12-09
covers:
  - src/render/
tests:
  - tests/gpu_cache_test.cpp
  - tests/render_registry_test.cpp
  - tests/render_pipeline_test.cpp
  - tests/render_golden_test.cpp
  - tests/libgui_bgfx_render_test.cpp       # ui/: libgui's renderer agrees with the linked libgui
  - tests/libgui_bgfx_conformance_test.cpp  # ui/: every libgui scene on the GPU vs its reference (local)
  - tests/ui_panel_render_test.cpp          # renderer/ui.cpp: a UI panel on a plane, read back against an sRGB reference
---
# Render

## Purpose
Everything between the ECS and the GPU: render data extraction, the swappable
pipeline, pass scheduling, GPU resource registries, and vertex formats.
Backend is bgfx (Metal on macOS, D3D/Vulkan elsewhere). `ui/` draws libgui
with bgfx: the editor's (WO-105) and a game's (WO-067, `renderer/ui.cpp`, the
`kUiView` (193) over everything else, then up to 4 panels into textures on
views 194–197; `docs/contracts/game-ui.md`). With `setScreenUiOnGameView` (the
editor's Play) the screen UI goes over the Game View's display target instead
of the backbuffer, and that target is `setGameViewSize`'s size (the game's
screen, letterboxed by the editor), no longer the Scene View's.

`wgpu/` is the second renderer, `forward-wgpu` on wgpu-native (WO-146), beside
this one and chosen per project; the third will be librhi's (WO-090). It shares
nothing above with bgfx's: its own device, surface (`wgpu_surface_macos.mm`
puts a CAMetalLayer on the window), frames in flight and read-back. Its shaders
are Slang (DR-0013): `shaders/triangle.slang` compiled to WGSL as the engine
builds (`cmake/EngineSlang.cmake`), and `useShader` takes one the shader cooker
made, refusing by name one cooked for bgfx, as `shader/shader_select.cpp`
refuses bgfx one cooked for wgpu (G3). Its bind group layout is the cooked
shader's bindings; `useMaterial` fills it by name, each texture binding getting
the material's texture of that name or its fallback (white, flat normal, from
the renderer's own 1×1 textures), or a loaded texture from the registry. A
texture this renderer did not upload is refused, as is a shader binding
anything but its declared textures and samplers.
`useMesh` takes a cooked mesh and draws it indexed: the vertex layout is the
mesh's own cooked flags (`assetlib::kVertexAttributes`), read at the locations
the shader's cook recorded for each attribute, and a shader and mesh that
disagree on one are refused by its semantic. bgfx builds its layouts from the
same flags (`gpu::createVertexBuffer` takes them; `gpu_bgfx.cpp` makes one
layout per flag set).

**The upload seam serves the running renderer** (`gpu_backend.h`): bgfx's
backend or wgpu's (`wgpu/wgpu_gpu.cpp`), so under forward-wgpu the loaders make
wgpu buffers and textures; with none installed it is headless (the server's). So far it draws one program and one mesh;
the forward pipeline's passes come over one at a time (WO-146's log).

## Texture ownership: the cache is the authority

`GpuResourceCache` refcounts by KEY, because a handle is a slot index the
registry recycles. `keyFor(handle)` (added 2026-09-06) is the reverse lookup an
unload API needs — without it `AssetService::unloadTexture` had no way to reach
the refcount and removed from `TextureRegistry` directly, destroying textures
other materials still referenced (BUG-0051). A linear scan on purpose: unload is
a cold path, and a maintained reverse map would be a second copy of the identity
relation, which is the state that goes stale in exactly the way this fixes.

**`refs == 0` means EVICTABLE, NOT DEAD.** Releasing the last reference does not
destroy; eviction is a budget decision, wired 2026-09-06 as
`EngineConfig::textureBudgetMB` and run on the same ~1 s tick as the mesh sweep.

**Eviction needs no in-use scan, and that is the payoff of the refcounts being
right.** The mesh sweep walks every world to build an in-use set, because a mesh
is referenced by components the cache cannot see. A texture is referenced through
this cache, and `evictOverBudget` never touches a referenced entry — so the
in-use question is already answered. That was only trustworthy once
`unloadTexture` stopped bypassing the refcount (BUG-0051), which is exactly what
the ctor's "eviction needs the reference counts to be complete first" was
waiting on.

## Skinning (GPU)
Bone palettes are uploaded as a vec4 array uniform (`u_boneMatrices`,
`kMaxDrawBones` = 128 bones × 4 vec4), **ONCE PER ITEM — not per submit** (audit R4). bgfx uniform
VALUES persist across submits, so one upload covers every range that item draws;
uploading inside the material bind re-sent 4.7 KB per range per frame for identical
data. This is also why skinned items are the one thing R18 does NOT expand into
per-range draws: expansion scatters an item's ranges across the sorted list, other
items' palettes land in between, and each range would need its own re-upload. The
vertex shader (`vs_skinned.sc`) reconstructs mat4s and does 4-influence linear blend
skinning.

**Bone maps (WO-053).** A skinned mesh cooked at v7 may carry a bone map per range
(`Mesh::boneMap`, `SubmeshRange::boneMapOffset/Count`): its vertices' joints
index the map, not the skeleton. Such an item uploads per range instead,
`palette[map[i]]` gathered by `pipeline/skin_gather.h`, and a range whose map
is the one the uniform already holds uploads nothing (identical maps share a
table run). R4 becomes: whole-palette uploads plus mapped items equal skinned
items (`SubmitStats::skinnedMappedItems`, `boneMapGathers`, `bonesUploaded`).
The shadow pass draws a mapped caster whole only when every range shares one
map. The cook writes maps on a skeleton of at most 128 only where they send
less (BUG-0095): a gather costs a copy, so even same-size maps recorded slower
than one whole palette. `tests/skinned_bench.cpp` measures the three paths for
100 characters. The palette is the whole skeleton, up to `kMaxSkeletonBones` (1 024) and
sized by class (`animation/skin_palette.h`); one draw gathers at most
`kMaxDrawBones` (128, `skin::kDrawBones`), which the cook guarantees by
splitting any submesh that weights more. Extraction never reports more bones
than the item's palette holds (`SkinPalettePool::bonesAt`), so a skeleton
swapped since the animator last wrote the palette cannot send the gather past
it.

## View IDs
0 = shadow, 1 = scene (offscreen FB), 2 = backbuffer clear, 3 = MSAA resolve,
4 = game view; 5+ allocated via `m_viewCursor`. **190 / 191 / 192 = output encode**
for scene / game / backbuffer (colour stage A). **193 = `readPixels`' copy**, after
the encodes. ImGui uses 200+ (editor).

bgfx runs views in id order, so the output views sit after every engine view and
before ImGui. That caps `allocView` below 190, and `allocView` **asserts** it; the
number is `RenderContext::kFirstOutputView`, which the renderer's output view
constants are defined from.

## Reading pixels back (WO-098)
`Renderer::readPixels` is the contract's `capture` part on today's renderer: the
Scene or Game view's display target (RGBA8, sRGB-encoded by the output pass),
copied on view 198, after the UI (the Game View is read with the game's
screen UI on it, as the editor shows it), and read by bgfx a few frames later. It never blocks: the
first call asks for a copy (`ENG_NOT_READY`), a later one hands it over. An old
copy is handed back only while nothing newer was presented. `setOffscreen()`
makes a device with no window. `render_golden_test` compares three scenes with
`tests/golden/render/*.png` (recorded on Metal): a pixel is wrong past 6 of 255
in any channel; a scene fails past 0.2% wrong (2% on another backend).

## One view convention, and culling that follows it (WO-032, WO-033)

**Every view and projection is built in `view_math.h`**: `viewmath::lookAt`,
`perspective` and `orthographic`, all right-handed, matching the world. Audit
rule CAM-01 forbids calling `bx::mtxLookAt`/`mtxProj`/`mtxOrtho` anywhere else.
Until WO-033 every camera used bx's *left-handed* default over a right-handed
world. That mirrored the image (world +X landed on the left of the screen),
and the engine grew compensations instead of noticing. The editor camera's
strafe keys and yaw were flipped, and the pipeline culled CCW.

Both passes take their state from `pipeline/pass_states.h`:
`passstate::opaque(doubleSided)` and `passstate::shadowCaster()`. A cull bit
is *replaced* there, never OR'd on, and a `static_assert` refuses a state with
both bits. The opaque pass used to set both (`BGFX_STATE_DEFAULT` already
carries `CULL_CW`): that is cull mode 3, which Metal treats as "none" (macOS
culled nothing) and D3D11/Vulkan read past a three-entry table with.

The back-face bit is `CULL_CW`: CCW-front meshes through a right-handed view
reach the screen counter-clockwise. `tests/cull_mode_test.cpp` derives the bit
from `PrimaryCameraFinder` itself, pins that the camera's right lands on the
right, checks the frustum planes from the new matrices, and checks the editor
camera moves the way it looks.

## What an empty game pays (WO-050)

Nothing is created for content that is not there (decision record DR-0011):

- **The shadow map** (2048² D32F, 16 MB) is made by the shadow pass the first
  time a light casts (`ForwardPipeline::ensureShadowMap`) and kept from then.
  Until then the opaque pass binds a 1x1 R32F stand-in holding 1.0, so the
  sampler is never unbound and an accidental read means "not shadowed".
- **The editor's scene-view targets** (HDR colour, depth and display: 14 MB at
  1280x720) are made by the first `renderScene`, not by `init()`. A game
  renders to the backbuffer and never draws that view.
- **bgfx is compiled with `BGFX_CONFIG_MAX_DRAW_CALLS = 16383`**, not 65 535:
  its per-frame tables are sized from it at init. `ForwardPipeline` caps
  itself at 4 096 draws (the Metal uniform scratch overflows near 8 192), so
  65 535 could never be used. bgfx's heap went 86.5 -> 49.1 MB.

An empty project, windowed (`build-prof`): 204.7 -> 95.8 MB mapped, render
targets 72.2 -> 42.2 MB (what is left is the backbuffer HDR target and its
depth, which the frame needs). The rest of bgfx's 49 MB is its other
compiled-in tables and command buffers, which this engine cannot size at
runtime; the custom RHI is what replaces them.

## Invariants
- Row-major matrices, row-vector convention (`v * M`), matching bx.
- Scene renders into an offscreen FB at ≥ window resolution (panel downscale
  = free SSAA); recreate only on >8px delta (resize-thrash hysteresis).
- All GPU resource creation/destruction on the main thread.
- `AssetRegistry::getMesh` is for drawing: a mesh without GPU buffers is
  missing to it. What reads a mesh's data (a save) uses `meshRecord`, which a
  headless host's primitives answer too (BUG-0266).

## A texture payload must match its header (BUG-0118)
`gpu::textureSizeMatches` compares a cooked texture's bytes with the size bgfx
will compute for its width, height, format and mip chain, through
`bgfx::calcTextureSize`, which is pure and safe on a worker. The three
cooked-texture upload sites ask it before staging, next to
`textureFormatSupported`. A truncated .ctex is now "payload does not match its
header" and the white fallback, not a SIGTRAP in a debug bgfx or a read past the
buffer in a release one. `gpu_seam_test` section 6 pins it.
