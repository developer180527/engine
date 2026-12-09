---
status: plan
id: WO-145
title: The renderer contract made complete and judged — the picture specified and checked against reference images, poses and UI in the table, a frame budget, and what "three renderers" means
program: renderer
priority: P1
size: L
state: active
claimed: 2026-12-10
owner: claude
depends: []
contracts: [renderer-provider]
touches:
  - include/eng/eng_renderer.h
  - docs/contracts/renderer-provider.md
  - tests/renderer_conformance/
  - docs/process/decisions/DR-0039-the-renderer-contract-is-a-versioned-c-table.md
source: research 2026-12-08 (Unreal's RHI under one renderer and its scene proxies, 1-2 frames behind; Bevy's extract and pipelined rendering; Godot 4's three renderers over one content set, and RenderingDevice built around Vulkan then bent for D3D12 and Metal; Unity's render pipelines, whose switch breaks materials; Filament's SwapChain as the one place native handles enter, and its published PBR spec; Frostbite's FrameGraph)
---
## Why
DR-0039 and `eng_renderer.h` already follow what works elsewhere: extract then present (Bevy's sync point, with the renderer free to overlap the next frame), the world read in batches and change streams during extract only, native handles only in a surface's description (Filament), views as lenses, assets cooked per renderer profile from the engine's source (the opposite of Unity's per-pipeline materials), capability bits, optional parts by name and version, written lifetimes and threads, and a protocol conformance suite on the C API alone.

What it does not yet say, found 2026-12-08:
1. **The picture.** The suite checks the protocol and runs on the null renderer, which draws nothing. Nothing says what a renderer must draw from the world or how: which components, light units, the BRDF, shadows, the colour pipeline beyond tone mapper and exposure. bgfx and librhi could pass every rule and draw two different games.
2. **Skinning.** There is a skeleton asset kind, but no pose data in the public world API; the bgfx renderer skins from engine internals. A renderer behind the table could not draw an animated zombie.
3. **UI.** `eng_ui.h` says the game's UI is drawn by the renderer, and WO-100 has the renderer draw the editor's; the table has no part for either. A renderer behind it could not show the Last Rotor's HUD.
4. **Which three renderers.** DR-0039 freezes the contract once three have held it, without saying which. The null renderer draws nothing. Godot's lesson is that the one that matters has different constraints; bgfx and librhi are both desktop forward renderers.
5. **The frame budget.** Renderer threads are allowed; how many frames may be in flight, how long extract may take, and how late picking may answer are not stated (Unreal states 1-2 frames behind).
6. **Growth.** The render graph (WO-133) and custom shaders (WO-139) will each change the contract; nothing says they arrive as optional parts rather than by changing the core table.

## Done when
**The picture specified**
- [ ] `renderer-provider.md` gains the picture: the components every renderer draws and how (mesh renderer, light, camera, skinned mesh), light units, the BRDF, shadow expectations, the colour pipeline end to end, and what each capability bit changes
- [ ] a reference set: the Last Rotor's town square, a material sweep (roughness by metallic), each light kind with shadows, a skinned character, game UI; each a scene file, a set of views and a reference image with a per-feature tolerance
- [ ] conformance in two parts, protocol (exists) and picture (new); the picture part captures through the `capture` part and compares; a renderer without a capability skips that feature's images and says so

**Everything a frame needs, in the table**
- [ ] poses: skinned meshes' bone matrices readable during extract (a world component or an optional part), or the rule that a renderer skins from clip and time itself, decided and written; the reference skinned character passes on a renderer behind the table
- [ ] a `ui` part: the game's UI draw lists handed to the renderer during extract; WO-100 uses the same part for the editor's

**Judged**
- [ ] the frame budget written and measured by the suite: at most N frames in flight, extract within a stated share of the frame, picking within one frame
- [ ] DR-0039's freeze made concrete: frozen when bgfx (WO-099), wgpu (WO-146, WebGPU's constraints) and librhi (WO-090) pass both parts; the null renderer passes the protocol and does not count
- [ ] growth rule: the graph, custom materials, UI and readback each arrive as an optional part with its own version; the core table changes only by its contract version until frozen, and not after

## Contract
Nothing: version 1's table and rules stay; poses and UI arrive as additions, and the picture part judges what renderers already draw.

## Not in scope
The render graph itself (WO-133). Custom shaders (WO-139). Building the third renderer: this order says what it must be, not when.

## Log
- 2026-12-10 the owner decided: poses are the engine's bone palettes, read during extract (every renderer skins, none animates); UI is libgui's triangle form in the packet; UI first. WO-124's `touches` narrowed by the owner so this order holds `eng_renderer.h`; the pose call goes there, not `eng_anim.h`. The `ui` part, game half (contract 3): `EngFramePacket` carries `EngUiDrawList`s (libgui's mesh, chunks of at most 65536 vertices, atlas pages with versions, its libgui contract) and `EngUiTexture`s by id; `ENG_RENDERER_CAP_UI`. The kit refuses bad ranges by name (indices, chunks, batches, image ids); every renderer's suite checks it. forward-bgfx takes each list into bgfx's transient buffers during extract (arrays live during extract only, as every packet array) through `LibguiBgfx::prepare`/`submit`, draws it over its surface after the views (over black when none drew there), and refuses another libgui contract once by name. `RendererDriver::prepareUi`/`uiDrawList`/`createUiImage` hand a `LibguiUi` on. `renderer_driver_test` draws a libgui frame (a square, an image, a glyph) over the camera's view; twelve mutations caught. Not yet: `GameUi` hands its frames to the driver at the boot switch; world panels; the editor's UI is WO-100's.
- 2026-12-10 poses (contract 4): `EngRendererHost::get_pose(entity)` gives an entity's bone palette, the whole skeleton's matrices laid out as a view's, during extract only (REFUSED outside; NOT_FOUND: bind pose); the kit refuses a host without it. `RendererHost` serves the sim world's `SkinnedMesh` palette as the IRenderer path reads it, gated by `setExtracting` around the driver's extract. forward-bgfx now builds skinned engine-cooked meshes and copies each skinned entity's pose into a palette of its own and a stand-in skeleton in its mirror (a pose past 1024 bones: bind pose, said once). `renderer_conformance_bgfx_test` moves a one-bone cube by its pose; `renderer_driver_test` does it from a real `SkinnedMesh`; eight mutations caught. Not ticked: the reference skinned character is the picture set's (first item group).
