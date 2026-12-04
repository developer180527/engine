---
status: as-built
tier: hardened
verified: 2026-12-04
parses-external-input: true
covers:
  - src/runtime/
tests:
  - tests/sim_world_test.cpp
  - tests/runtime_raii_exit_test.cpp
  - tests/determinism_gate_test.cpp
  - tests/sim_command_test.cpp
  - tests/move_composition_test.cpp
  - tests/transform_authority_test.cpp
  - tests/sim_intent_test.cpp
  - tests/sim_command_exec_test.cpp
  - tests/sim_replay_test.cpp
  - tests/asset_ready_test.cpp
  - tests/async_loader_test.cpp
  - tests/script_host_test.cpp
  - tests/kit_lifecycle_test.cpp
  - tests/residency_test.cpp
  - tests/api_primitives_test.cpp     # the jobs/memory/drawSubmit contract
  - tests/fuzz_scene_loader_test.cpp   # the cooked scene SceneService consumes
  - tests/fuzz_scene_service_test.cpp  # SceneService itself, over hostile scenes
  - tests/mesh_dedup_test.cpp
  - tests/material_name_test.cpp
  - tests/input_test.cpp
  - tests/input_config_test.cpp
  - tests/nav_test.cpp
  - tests/prev_snapshot_test.cpp
  - tests/sim_purity_check.cpp
  - tests/soak_engine.cpp
# NOT `hardened`, despite being the most-tested subsystem here (11 tests incl.
# a days-long soak). Endurance evidence is overwhelming; HOSTILE-INPUT evidence
# is not. The runtime parses input.json itself (hardened by inspection in audit
# H.4, covered by input_config_test — but never fuzzed), and SceneService reads
# cooked scene binaries whose byte-level parse lives in assetlib. Volume of
# tests is not the same as adversarial coverage.
# Blocker to `hardened`: a fuzz target for the scene deserializer (already the
# next planned target in docs/plans/automated-testing-soak-fuzz-plan.md) and/or
# input.json. Raise the tier when one exists — not before.
---
# Runtime Core

## Purpose
The engine SDK's core: owns the platform (OS window), the ECS world, all
content registries, the renderer, plugins, and the frame loop. A game links
`engine_runtime` and uses this subsystem as its entry point — no editor code
required.

## Architecture
- **`EngineRuntime`** (`runtime.h/.cpp`) — the root object. Owns everything
  below, wires it together in `init()` driven by `EngineConfig` (project root,
  window size, asset database opt-out). Construction order matters: content
  registries are declared before `m_ctx` and `m_renderer` so addresses are
  stable and destruction order is reversed.
- **`IPlatform`** (`platform.h`) — window/event abstraction.
  `GlfwPlatform` is the default (stock OS window); `HeadlessPlatform` returns
  a null native handle, which makes the runtime skip bgfx entirely (servers,
  CLI tools, tests). Custom platforms embed the engine in existing windows.
  `PlatformConfig::hideTitleBar` suppresses the OS title bar's DRAWING while
  keeping a fully decorated window — resize, snap, minimise, maximise and the
  window buttons all keep working. It is deliberately NOT an undecorated
  window; `platform/title_bar.h` carries the reasoning and the per-platform
  state (macOS implemented, Windows written-but-unverified, Linux falls back to
  a real bar). Only the editor sets it: a shipped game window keeps its title
  bar. Title-bar suppression reaches past GLFW/SDL to the native window, so
  CMake selects the implementation by OS rather than by window backend — which
  is why adding it did not fork the two window backends.
- **`wsi::`** (`platform/window_ops.h`) — the *per-window* seam, for hosts that
  drive more than one. `IPlatform` models exactly ONE window
  (`nativeWindowHandle()`, not `nativeWindowHandle(w)`), which is right for a
  game and wrong for a tool: a detached panel is its own OS window, and a host
  must query focus, poll keys and lock the cursor per window. So `wsi::` is free
  functions over an opaque handle, with one implementation TU
  (`window_ops_glfw.cpp` / `window_ops_sdl3.cpp`) selected by
  `ENGINE_WINDOW_BACKEND` in the same branch as the `IPlatform` implementation —
  the same backend choice made twice, so a build cannot pair a GLFW platform
  with an SDL window seam.

  It **moved here from `src/editor/`** (namespace `edwin`), where it had made
  multi-window support an ImGui-editor privilege: a Qt or Rust editor got the
  single-window `IPlatform` and had to reinvent this against GLFW directly,
  which is the coupling the SDK exists to prevent. The editor is a consumer of
  the SDK, not a layer of it.

  The SDL3 implementation had **never been compiled** while it lived in the
  editor (the editor's SDL3 path was incomplete, so its TU was excluded); it
  builds now under `ENGINE_WINDOW_BACKEND=sdl3`.

  The seam also carries the **window input source's** backend needs:
  `pollKeyboard` / `pollMouseButtons` (bulk, into the engine's own code space —
  ~350 out-of-line calls per frame would otherwise make the input system's cost
  a property of how the seam is compiled), plus `InputSink` / `installInputSink`
  / `feedNativeEvent` for scroll and text, the two inputs neither backend can
  poll. GLFW delivers those as callbacks and SDL as events; both reduce to
  "call me when this happens", so the sink reconciles them and no consumer ever
  learns which it is behind.

  **This is what made GLFW conditional.** `input/input_system.h` used to
  `#include <GLFW/glfw3.h>` and branch on `ENGINE_WINDOW_BACKEND_SDL3`
  throughout, so every TU touching input pulled a windowing library in — an
  SDL3 build linked GLFW, and so did a host supplying its own window. The header
  now names no backend at all (289 -> 158 lines, zero `#ifdef`), each library is
  reachable from exactly two TUs — its `IPlatform` and its `window_ops` — and
  `engine_runtime` links only the one selected. Verified: `libglfw3.a` is in the
  SDL3 link line before the change and absent after.
- **A mesh's material is its first submesh's** (BUG-0064). `AssetService` used
  to bind `matHandles[0]` to every mesh. A single-submesh mesh gets no per-range
  materials, so it drew with the file's first material, which for an OBJ is
  Assimp's untextured default. `loadMesh`, its LOD levels and the async upload
  now take the first submesh's `materialIndex`.
- **Cameras are right-handed** (WO-033). `PrimaryCameraFinder` builds its view
  and projection through `render/view_math.h`, like every other camera. Before,
  it used bx's left-handed default and the image was mirrored left-to-right.
  Kits whose look or strafe signs were tuned by eye may now be backwards:
  `docs/guides/view-handedness-kit-migration.md`.
- **Native handles on an unknown OS are a compile error** (WO-006). The
  GLFW, SDL3 and `wsi::` window-handle getters end in `#error "port: …"` rather
  than `return nullptr`, because a null handle means nothing renders and nothing
  says why. Display-connection getters keep a marked `// any OS:` fallback: only
  X11 and Wayland need one. `GlfwToolWindow` used to hand out an X11 id on a
  Wayland session while the main window handed out a Wayland surface; it now
  follows the main window's order.
- **UI input** (`platform/ui_input.h`, 2026-09-27) — what a GUI toolkit needs
  from the window, backend-free: pointer in window points, wheel in the unit the
  device reported, keys with auto-repeat, typed TEXT (not keys: dead keys, IME
  commit), IME composition, focus loss; and back to the OS: clipboard, cursor
  shape, text-input area. `IPlatform` gained `enableUiInput` / `takeUiEvents` /
  `windowSize` / `clipboardText` / `setClipboardText` / `setUiCursor` /
  `setTextInput` / `keyboardConvention`, all with do-nothing defaults, and OFF
  until enabled — a game and the ImGui editor (which keeps ImGui's own backends)
  see no change. Before this only ImGui had UI input, through ImGui's GLFW/SDL
  backends, so any other GUI had to talk to GLFW or SDL directly and a new OS
  meant porting each GUI. Now the platform translates once: SDL3 in
  `pollEvents` (its queue is process-wide, so events are filtered to this
  window), GLFW through CHAINED callbacks installed once (ImGui and the
  `wsi::` input sink keep running). `keyboardConvention()` (Apple/PC) is a
  property of the platform, not the compile target, so an unusual OS reports the
  one it follows. Consumed by the libgui experiment; exercised live on both
  backends (mouse on both, keyboard on SDL3), no automated test yet.
  **Tool windows** (`IToolWindow`, same day): `IPlatform::createToolWindow`
  makes a secondary OS window — a torn-off panel — sharing the platform's event
  pump (SDL routes each event by window id; GLFW installs the same chained
  callbacks per window, each with its own sink). Positions, `contentOrigin` and
  `globalPointer` are desktop POINTS, the unit both backends place windows in.
  Default null: a platform that cannot make windows (headless, console, phone)
  keeps floating panels inside the main window. GLFW tool windows expose X11
  handles only (no Wayland yet). Verified live on SDL3: a libgui tab dragged
  onto the desktop becomes its own window.
- **Live resize** (2026-09-30): `IPlatform::setLiveResizeHook`. On macOS a
  window-edge drag runs the OS's modal loop inside `pollEvents`, so the app's
  loop is blocked until the mouse is released and the last frame is stretched.
  SDL3 delivers `SDL_EVENT_WINDOW_EXPOSED` (data1 = 1) to event watchers during
  that loop; the hook draws a frame from there with `frameBegin(dt, false)`,
  which skips the poll it is already inside. Default: never called. GLFW has no
  equivalent wired yet. Used by the libgui experiment; verified that a resize
  drag ends with the layout at the new size, no automated test.
- **`Key` covers what GUIs and shortcuts need** (2026-09-27): Home/End/PageUp/
  PageDown/Insert/CapsLock/Menu, punctuation by US-layout position, and the
  keypad — additive, GLFW-valued like every other Key, static_asserted in
  `window_ops_glfw.cpp` and mapped in `sdl3_keymap.h`, which also gained the
  reverse `fromScancode` built from the same table.
- **Three budgets, and only two of them evict** (2026-09-06).
  `EngineConfig::meshBudgetMB` and `textureBudgetMB` free memory; `memBudgetMB[]`
  is a per-tag SOFT ceiling that warns once and keeps allocating. Conflating them
  is the mistake the naming invites, so `mem_test` asserts the softness.
- **`unloadMesh` releases the texture references `loadMesh` took** (2026-09-06).
  It did not, so a scene's textures stayed at refs > 0 forever — invisible until
  texture eviction was wired, at which point the cache correctly refused to evict
  them and the budget reclaimed nothing on the normal path.
  `MeshResidency::textureKeys` records one key per acquire.
- **A skinned load SUPERSEDES the cache entry, it does not overwrite it**
  (2026-09-07). A caller passing `outSkin` cannot be served from the cache, so it
  falls through to a full load — and because `AssetService::m_skeletons` is
  assigned nowhere in the tree, that fall-through is universal, not rare. The
  full load's `m_loadedMeshes[key] = {...}` used to discard the old entry, taking
  with it both the texture references that load had acquired and its `refs`, so
  the two fixes above were dead on every skinned mesh. The entry is now re-keyed
  to `"<path>\n#superseded:<n>"`: `unloadMesh` and `evictOverBudget` match by
  HANDLE and walk the whole map, so old holders still drain correctly, while
  path lookups reach only the new entry. Pinned by `mesh_ownership_test` §6–§7.
- **Extended-range (HDR) output** (2026-09-18, colour stage C). `EngineConfig::
  hdrOutput` is off by default. Boot configures the SURFACE first
  (`IPlatform::enableHdrOutput`, implemented for macOS in
  `platform/hdr_surface_macos.mm`) and only then asks the renderer for an RGBA16F
  backbuffer, because the layer must be extended-range before bgfx builds a
  swapchain against it. `hdrOutputActive()` reports what actually happened. Each
  frame the backbuffer's `DisplayTransform` carries the surface's encoding and the
  headroom read fresh from the platform — it moves with the user's screen
  brightness, so it is never stored. Windows/Linux return false and stay SDR.
- **Grading LUTs by path — `LutLibrary`** (2026-09-17, colour stage B). A camera's
  `ColourGrading::lutPath` resolves through `services/lut_library.h`: parsed once
  per path, failures cached as null and logged once, the cache dropped when the
  project changes, no allocation on a hit (keyed by the string the component
  holds). Paths are untrusted: absolute and `..`-escaping paths are refused before
  the filesystem is touched, files over 64 MB unread. `tick()` resolves the primary
  camera's grading into the backbuffer's display transform; the editor does the
  same for its game view. `PrimaryCameraFinder::find` hands the grading back as a
  pointer — never copied, because a copy would allocate the path every frame.
- **Cooked textures upload in the colour space the cook recorded** (2026-09-17,
  colour pipeline stage A). `cookedColourSpace` (`services/texture_colour.h`) is
  the one rule for AssetService's sync load and async stage and the editor async
  loader's two cooked paths: sRGB when the header says so; linear otherwise,
  with a once-per-process warning for a legacy (pre-v3) cache and a fallback when
  the GPU has no sRGB variant of the format. The async loader's source-image path
  takes the material slot's colour space as a required argument.
- **Texture unloading is REFERENCE-BASED** (2026-09-06). `AssetService::
  unloadTexture` releases one reference for a texture `m_texCache` owns and lets
  the cache's destroyer do the eventual registry removal; textures the cache does
  not own — the async drain and the importers add to the registry directly — are
  removed directly, and the async path->handle map is invalidated in the same
  operation. It used to be a bare `removeTexture`, which destroyed shared
  textures on the first unload (BUG-0051).
- **`IRenderer`** (`render/renderer_interface.h`) — what the runtime actually
  holds, as a `std::unique_ptr`. Two implementations: `Renderer` and
  `NullRenderer`, chosen once in `initRenderer()` and never asked about again.
  This replaced `if (!m_headless)` around render calls; four such guards are gone
  and the five that remain are platform, semantic, or work-skips rather than
  renderer guards. See `docs/rhi/headless.md`.
- **`Renderer`** (`renderer.h/.cpp`) — owns the GPU device lifecycle,
  framebuffers, and the swappable `IRenderPipeline`. Borrows the ECS world and
  registries from `EngineRuntime`. See `src/render/info.md` for the pipeline.
- **`RuntimeContext`** (`runtime_context.h`) — the editor-free service bundle
  handed to plugins, services, and (wrapped) editor panels.
- **`PluginRegistry`** (`plugin_registry.h`) + **`IEnginePlugin`**
  (`plugin.h`) — engine subsystem plugins (physics, scripting, audio) with a
  strict per-frame phase order: `onUpdate` → `onPhysicsStep` →
  `onPostPhysics`. Two optional **edges** (`setEdges`) are broadcast before
  every plugin and after every one, whatever order plugins were added or
  hot-reloaded in. The C world API (`src/capi/eng_world.cpp`) runs its systems
  there: FIXED_UPDATE and UPDATE on the first edge, POST_PHYSICS and LATE_UPDATE on the last.
  Editor UI is `onEditorUI()`, drawn through the engineUi*
  facade rather than any toolkit — see `EngineUiBackend` in
  `include/engine/engine_api.h`.
- **`AssetService`/`SceneService`** — async asset loading (worker thread
  decode, main thread GPU upload) and binary scene loading. Meshes and textures
  are addressed by cooked PATH; **materials by authored NAME** (`"rust"`, not
  `<uuid>.cooked`) resolved through an index over `<cache>/materials`, because a
  shipped dist has no registry to turn a path into a uuid. Two invariants there:
  one Material per name (a spawner calls it per entity, so repeat calls return
  the same handle), and `unloadMaterial` must evict that name — `MaterialHandle`
  is a bare slot index over a free list with no generation counter, so a stale
  cache entry does not go invalid, it starts naming whatever material next took
  the slot. Pinned by `tests/material_name_test.cpp`. `textureCache()` exposes the
  cooked-texture dedup cache read-only, for the VRAM census — which existed since
  Phase 2 and could never be called, because the cache was private. The census
  only sees the COOKED path: a scene referencing source `.fbx`/`.gltf` loads via
  `AsyncLoader` + the importers, which create textures directly and bypass the
  cache (see `docs/plans/renderer-audit-and-plan.md`).
  MESHES are deduped by cooked path too, as of 2026-08-05, through the same map the
  async path uses — and the fix is worth knowing because of how it failed. That map
  lived inside `AsyncState`, which `ensureWorker()` creates LAZILY, so a scene that
  loaded every mesh synchronously (the cooked fast path) had no cache at all: each
  entity created its own vertex+index buffers, and bgfx's pool is
  `BGFX_CONFIG_MAX_INDEX_BUFFERS` = 4096. A 50 000-entity scene drawing 176 distinct
  cooked meshes loaded 4 089 and then failed 45 911 times, rendering 8% of itself. The
  map now lives on `AssetService` beside `m_texCache`, which is the level it should
  always have been at — textures avoided the bug only because their cache already sat
  there. Found by `scripts/gen_fuzz_scene.py`; every prior stress scene used
  `engine://primitive/cube`, one shared mesh, so nothing ever allocated a second
  buffer pair. Pinned by `tests/mesh_dedup_test.cpp`, which loads ONE cooked path
  5 000 times — past bgfx's 4 096 pool — so it reproduces the original failure instead
  of merely checking that a handle is reused: with the dedup removed it reports 907
  invalid handles, 4 096 buffers and 4 093 registry meshes.
  The residency entry also carries the mesh's **LOD chain**. It has to: a cache
  HIT that returned without handing back the levels gave exactly the first entity
  per mesh a chain and every subsequent one none, so 20 000 objects sharing 176
  meshes produced 176 LOD'd entities — indistinguishable, at scene scale, from LOD
  not working. Each level is a real `Mesh` with its own buffers, since the entire
  point is that it carries fewer triangles, and levels inherit level 0's bounds so
  the cull sphere that chose the level is not altered by the choice.
  `tests/fuzz_scene_service_test.cpp` drives `SceneService::loadScene` itself
  over hostile cooked scenes — real `AssetService`, real flecs world, real
  cooked meshes, bgfx on the **Noop** backend so every handle path runs without
  a GPU. The parse fuzzer (`fuzz_scene_loader_test`) cannot see any of what this
  asserts, because these are the CONSUMER's own failures:

    - a REJECTED load must leave nothing behind. Spawning half a scene and then
      returning 0 is a leak no parse test can detect.
    - load → unload must be exactly balanced against the world's entity count.
      This is the property that makes level streaming possible at all.
    - parent links must terminate. `parentId` is attacker-controlled, so
      self-parent, duplicate ids and 40-deep chains all arrive here.
    - handle hygiene: an unissued or already-unloaded handle is `false`, never
      a crash, and `sceneEntityCount` must agree with what the world gained —
      unload destroys from that list, so a disagreement is a leak or a
      double-destroy waiting to happen.

  6 000 explore cases pass clean; SceneService held up. Since a passing fuzzer
  proves nothing on its own, the properties are mutation-verified: removing the
  `destruct()` in `unloadScene` reports the leak, and swapping `safeReparent`
  for a raw `child_of` aborts inside flecs' childof-depth recursion. The second
  is worth stating precisely — the cycle is caught by flecs dying, not by the
  ancestor-walk assertion, which only covers a cycle flecs would tolerate.
- **The engine API's PRIMITIVE tier** (`engine_api.cpp`, bound in
  `runtime_boot.cpp`). The table long exposed the engine's SUBSYSTEMS —
  physics, animation, nav, audio — which are finished opinions: a developer who
  wants their own animation system cannot build one out of them, only adopt
  ours or fork. `jobs`, `memory` and `drawSubmit` expose what those subsystems
  are built ON, so the engine's animator becomes the DEFAULT rather than the
  only option.
    - `jobs` — the engine's own pool. A kit spawning private threads competes
      with the pool already saturating the machine. Blocking `parallelFor`
      only: a job handle crossing a module boundary means the module owns a
      lifetime the host allocated, and a kit unloaded mid-job takes the process
      with it. Async can be appended in v2, which is what per-group versioning
      is for. `onMain` defers to the main thread, and its queue is DRAINED
      (`jobs::drainMain`) immediately before kits are dlclosed and before plugins
      detach — a queued callback is a function pointer into a dylib, so one left
      pending when that library unmaps is a jump into freed code the next time the
      frame loop pumps.
    - `memory` — tagged heaps plus the frame arena, so kit allocations are
      visible to the budget telemetry instead of hiding in malloc. `frameAlloc`
      REFUSES anything the arena cannot serve FROM WHAT REMAINS, not merely
      anything larger than the arena: `FrameArena` spills to the heap on overflow,
      which suits engine code that overshoots slightly and is wrong for a module
      that can ask for anything. Checking total capacity let a request that fits
      an empty arena through against a nearly full one, which is the spill the
      guard exists to prevent.
    - `log` — a module's own CATEGORY in the engine's ring, as opposed to
      `core.logInfo`'s one-liner (which lands under "Script"). A subsystem gets
      its own row in the Internal Console's table, its own per-level filters and
      its own Solo button. Three properties are load-bearing:
        * THE NAME IS COPIED. A literal in a module's dylib would dangle the
          instant that module unloads, and both the registry and every buffered
          record hold pointers to it — the same class of hazard as a deferred
          `onMain` callback outliving its library. `elog::categoryCopied`.
        * `enabled()` EXISTS SO FORMATTING CAN BE SKIPPED, and `write()`
          re-checks it, so a module that ignores the advice still cannot defeat
          the console's filters.
        * MESSAGES ARE PRE-FORMATTED and passed with `"%s"`. Nothing variadic
          crosses the boundary in either direction: a stray `%n` in a module's
          message would otherwise read the HOST's stack.
    - `drawSubmit` — geometry with no entity and no component, reset once per
      frame by `Renderer::endFrame()`. The primitive for a renderer-facing system
      the engine never modelled. Bound to the renderer at boot and UNBOUND at
      shutdown, or a kit ticking late would submit into a destroyed one.
      THREAD-SAFE, because the tier also ships a job pool and the intended use is
      a kit's particle system; capped at 1 024 submissions a frame, because the
      list is filled by code the engine does not own.
      The reset is deliberately NOT in `Renderer::frame()`: that flips bgfx, so the
      runtime calls it only with a window, while the binding is unconditional — and
      a headless server therefore accumulated every submission for the life of the
      process, ~480 KB/s at 100 a tick, drawn by nobody.
  All three are published unconditionally, including headless: `drawSubmit`
  accepts and discards without a renderer rather than going absent, so a kit that
  draws runs unchanged on a dedicated server instead of branching on capability.
- **`AsyncLoader`** (`async_loader.h/.cpp`) — legacy import path used by the
  editor for source-format assets (FBX via Assimp etc.).
- **Input** (`input_system.h`, `input_map.h`) — polled GLFW state with
  action/axis bindings; chains scroll/char callbacks so ImGui keeps working.

## Frame Loop
The runtime owns the loop skeleton; apps supply the body:
```
engine.run([&](float dt) { ...; engine.tick(dt, view, proj); ... });
```
`frameBegin(dt)`: poll events → minimize-wait → resize → clamped dt (≤50ms)
→ drain async GPU uploads. `frameEnd()`: `bgfx::frame()`. `tick()`: gameplay
systems → animation → `flecs::world::progress()` → scene render.

**Pacing (WO-061, DR-0040).** `paceFrame()` limits the frame rate: to about the
display's refresh, to `graphics.maxFps`, or to `graphics.unfocusedMaxFps` without
focus (project.json; `setFrameCap` at run time). `frameBegin` calls it before the
events; `engStep` calls it at its end under `ENG_PACING_ENGINE`. Unseen, `engStep`
draws nothing and waits for events or the next simulation step. So do the editor
and `engine_host`: they ask `canPresent()` and skip drawing. `graphics.vsync: false`
(`setVsync` at run time) stops presenting from waiting for the display; with
no cap there is then no limit, and a cap is held by the limiter alone.

**The step primitives (WO-070).** `frameBegin` is now pump + pacing wait +
resize + dt + `frameHousekeeping()` (profiler frame, frame arena, debug-draw
reset, uploads, residency sweep). The C API's `engStep` (`src/capi/`) calls the
pieces itself, because it must never pump or wait (DR-0030):
`frameHousekeeping()`, then `canPresent()` (false while minimised), then
`tick(dt)` or `tickNoRender(dt)` (the simulation keeps its rate while nothing
can be shown), then `frameEnd(present)` (`present=false` resets the frame's
lists without presenting). `simulationTicks()` counts fixed steps.
`primitiveMesh(name)` hands the C API a built-in mesh's handle (its
`engGetPrimitiveMesh`) without it including `src/render`; invalid headless,
where the primitive library is not built.
Display modes cross the C API in pixels: the platform's `MonitorDesc::modePixelScale`
says what one of its modes is measured in (`platform.h`).
`eng_step_test` holds `engStepWithDelta` to the same ticks and world hash as
this loop.

## Is the simulation reproducible? (`sim_hash.h`, `sim_classification.cpp`)

Until 2026-09-08 nothing measured it, so the sim had structural tests ("does the
query follow the world") and none that asserted "these inputs produce this
outcome". `tests/determinism_gate_test.cpp` is the instrument;
`runtime/sim_hash.cpp` is the mechanism.

**It measures ECS-OBSERVABLE determinism.** It hashes classified components. It
does not hash `JPH::PhysicsSystem`, `lua_State`, `AnimatorSystem::m_contexts` or
kit members, so a green tier means "nothing that reaches a component diverged" —
not "the simulation is bit-identical". That window is real; see the test header.

The contact stream is classified too (WO-052): `ContactStream`, a world
singleton, is hashed record by record in its stored order, and each body's
`CollisionEvents` counts into it. Contacts reach a component, so they are in
the window.

The lane is `determinism`, **non-gating on purpose**: it reports divergences the
engine currently has. It exits non-zero only on an *unexpected* one, so a red
step means something new rather than the same known state.

### What it found on the first run

| | |
|---|---|
| ~~`Spinner` at frame rate~~ **FIXED** | `tickSystems()` ran the spinner query with FRAME dt, so `Transform` — a hashed component — advanced at render rate, and `m_animatorSystem.tick(dt)` two lines below had the identical defect. Both clocks now advance in the fixed step at `kSimDt`; see below. |
| ~~Collision order is a thread race~~ **FIXED** | contacts arrived from Jolt workers and became the order of `CollisionEvents`, which scripts iterate — divergent run-to-run in the same process. Sorted at the source, and the maps whose iteration drives body destruction and character stepping are now ordered (BUG-0054). |
| ~~`m_ecs.progress()` takes no `delta_time`~~ **FIXED** | flecs documents `0` as "automatically measure the time passed since the last frame", so the ECS pipeline advanced on wall time. It now takes an explicit `dt`, and the sim world's `progress` moved into the fixed step. |
| ~~`hid::nowNs()` inside the fixed step~~ **FIXED (WO-043)** | the tick boundary was wall-clock, read inside the step, and a catch-up frame folded every event into its first tick (a press and release in one frame lost the release). Each step's input window now ends where the frame's pump time and the accumulator put it (`runtime/sim_clock.h`); the step reads no clock. `sim_clock_test`; audit DET-01 holds with no debt. |

None of these are fixed here. Recording them is what the instrument is for.

### Clocks advance in the fixed step; poses are sampled on the frame

The fix for what the gate found, and the shape is worth stating because it is
the rule for every gameplay system added from here:

> **A component the simulation owns advances at `kSimDt`, inside the fixed step.
> Anything derived from it for display runs on the frame.**

`AnimatorSystem` is now split along exactly that line. `advance()` moves
`Animator::time`, `Animator::playing` and the crossfade clocks — simulation
state, hashed. `sample()` runs ozz, blending and the bone palette — presentation,
reading the already-advanced time and hashed by nothing. `tick()` is still both,
for the editor viewport, where there is no fixed step to hang a clock on.

Splitting rather than simply moving the whole thing has a second payoff: the
accumulator can run up to four fixed steps in one frame, and the old shape would
have sampled four poses to show one. Now it advances four clocks and samples
once.

`Spinner` moved the same way, into `stepSpinners()` — ONE body called from two
places at two rates, because two copies of that loop is how the two would drift.

`w.progress()` moved into the fixed step too, and the frame-rate call that
services the *edit* world now passes an explicit `dt`. It used to take no
argument at all, which flecs documents as "automatically measure the time passed
since the last frame".

**Editor behaviour: one deliberate change.** When no session is running,
spinners and animation still preview at frame rate, and a gizmo drag
(`pauseSystems`) behaves as before; `sim_world_test` covers that and Snapshot
play.

What *did* change is `SimState::Paused`. Pausing leaves `m_simulating` true and
simply stops calling `tickSimulation`, so gameplay clocks used to keep advancing
at frame rate while the sim was paused — and now they stop. That is the correct
behaviour rather than a regression (`Transform` and `Animator::time` are
simulation state, and a paused simulation advancing its own state is the bug),
but it is a change and the first version of this paragraph claimed there wasn't
one.

## The tick command record (`sim_command.h`)

Stage 1 of moving the engine from *"N systems mutate world state and the last
one wins"* to

```
per-tick commands -> one simulation -> authoritative state -> presentation
```

`simcmd::Buffer` records what the simulation was **told to do** each tick,
separately from the state that produced. Gameplay submits during `onUpdate`;
the buffer is then sorted into a canonical order, recorded and cleared.
**Nothing executes the commands yet** — the record is built and ordered, and the
executor arrives in stage 2 when `charMove` becomes a contribution.

**The property it exists for:** execution order is a function of the commands —
`(entity, source, kind, seq)` — **not of submission order**. That is precisely
what last-writer-wins lacked, and it is why two systems acting on one entity no
longer depend on plugin registration order for their outcome. Pinned by 200
randomised shuffles in `tests/sim_command_test.cpp`; removing the sort reddens
three assertions.

Choices worth knowing:

* **`entity` is `EntityId::value`, not a raw `flecs::entity_t`.** Raw ids are
  fine inside one process — `simhash::hashWorld` already sorts by them — but a
  command stream outlives a process: a replay file, a rollback buffer, a packet.
* **`source` is the axis a Transform-permission model could not express.** A
  cutscene, AI, player input and an ability are all "gameplay" with different
  priority; stage 2's composition rules key off it.
* **Submission has a phase, and it is enforced.** The buffer is reachable from
  `onFrame`, an editor panel and render-rate kit callbacks. A command submitted
  at render rate would land in whichever tick's buffer was open when the caller
  ran, making the tick's command set frame-rate-dependent — BUG-0053's defect
  class inside the subsystem built to remove it. The window is open only across
  `broadcastUpdate`; outside it `submit()` refuses, warns once and counts.
* **The payload is 32 bytes viewed as either `float a[8]` or `uint32_t u[8]`.**
  Float-only would have pushed `SetBodyType`'s enum, and any future entity id or
  tick number, through a float — silently lossy above 2²⁴.
* **Each ring slot carries its tick number.** Indexing by depth answers *"what
  did we do N ticks ago"*, which is what rollback wants, but a replay file and a
  server resimulation need `tick -> commands`, and a tick stream has gaps: the
  accumulator runs zero fixed steps on some frames and four on others.

It lives in `engine_core`, not `engine_runtime`, so a server or replay tool gets
it without the frame loop — which is also why its FNV comes from
`addon_protocol.h` (stdlib-only) rather than `game_module.h` (pulls flecs).

`EngineRuntime::setCommandRecording()` turns on a bounded ring of recent ticks.
Off by default: recording every tick of a long session is wanted by a test, a
replay tool or a netcode client, not by a game.

## Composing movement (`move_compose.h`)

Stage 2, and the first thing that *executes* the record. `JoltPlugin::charMove`
stored its argument (`st.desiredHoriz = ...`), so the last caller in a tick
silently erased every earlier one: input plus knockback, or AI plus a scripted
nudge, produced whichever result plugin registration order happened to select.

Checked rather than assumed, and it is narrower than it looks: **impulses on
rigid bodies already compose** — Jolt sums them. Character locomotion was the
only place with a real last-writer-wins.

`composeMoves` is a **pure function** — no world, no physics, no runtime — so
the part with a rule worth arguing about is testable without standing up a
simulation. Per entity:

1. Any `Exclusive` contribution is the **only** survivor — stronger than
   `Override`, because a root-motion clip authoring movement must not have a
   stray input contribution summed on top.
2. Otherwise the highest-priority `Override` sets the value, and `Additive`
   contributions from sources **strictly above** it are summed on top. That
   asymmetry is the rule: knockback overrides player input, but a cutscene
   still steers through a knockback.
3. With no `Override`, every `Additive` is summed.

Ties between **equal-priority** contributions go to the lower `seq` — first
claim, not last write — and are **counted**, so a genuine content conflict is
reported rather than silently decided. A contribution beaten by a *higher*
priority is **not** counted: that is the rule working, and a diagnostic that
fires on correct content gets muted. The count is taken against the settled
winner rather than while the winner is still being chosen, because the shorter
form of that fix is order-dependent (measured: the same three contributions
count 1 or 0 depending on arrival order).

Order independence is structural: the fold reads `source` and `seq` off the
commands and never off their position, so it neither requires a sorted buffer
nor can be broken by an unsorted one. `tests/move_composition_test.cpp` checks
it with 200 randomised arrival orders over 14 contributions, comparing the
conflict counters as well as the movement.

**What the shuffle check can and cannot catch.** It compares every arrival
order against a baseline computed by the *same* fold, so it detects
order-DEPENDENCE and is blind to a rule that is wrong but DETERMINISTIC — the
same distinction the `moves` gate tier makes below, where the instrument
measures reproducibility and not correctness. Which mutation you try decides
whether it says anything, and the two available ones fall on opposite sides
(both re-measured 2026-09-09 against the 14-contribution fixture):

| mutation | shuffle | explicit assertions |
|---|---|---|
| last-writer-wins (`addTo` → `setFrom`) | **144/200 mismatch** | 3 |
| tie-break inversion (`seq <` → `seq >`) | **0 mismatch** | 4 |

Last-writer-wins makes the result depend on which additive is folded last,
which the shuffle moves — so the shuffle catches it. Inverting the tie-break
changes the answer without making it order-dependent, so the shuffle cannot
see it and the §4/§5 assertions are what pin it. An earlier version of this
paragraph attached the "0 mismatches" figure to the last-writer-wins row; the
structural point was right and the example was the wrong one of the two.

The `moves` tier in `determinism_gate_test.cpp` covers the *path* rather than
the rule — the per-tick fold, `EntityId`→entity resolution, and the dispatch
order into Jolt — and asserts it is not a no-op: 17 280 contributions accepted,
5 760 composed movements delivered, 0 refused, 0 unresolved.

**Three limits worth knowing.**

* **Vertical is composed and not delivered.** `charMove` carries only the
  horizontal pair; vertical velocity is owned by `charJump` and gravity inside
  the character update. Root motion needs it and it arrives with the physics
  service group in stage 3 — composing it now keeps the rule whole, but nothing
  consumes it yet.
* **An entity with no `EntityId` keeps the old direct path**, loudly and once.
  A command names its target by stable id. When this was written one could
  not be minted inside the simulation: `generateEntityId()` is seeded from
  `std::random_device`. Since WO-097 `mintEntityId` gives replayable ids while
  a simulation runs (the world's `StableIdSequence`), so `charMove` could mint
  one instead; it has not been changed to. Such an entity still moves; it just
  does not compose.
* **`charMove`'s timing changed**, and it is kit-visible: movement used to be
  stored the instant the script called and now applies when the tick's
  contributions are composed, just before the physics step. A script that
  called `charMove` and read velocity back in the same tick would see the old
  value. Nothing in the tree does — but `Kits/` and `fps_shooter/` are
  gitignored, so no test here can see them.

## Transform authority (`transform_authority.h`)

Stage 3b, and deliberately a **backstop rather than the mechanism**. Stages 1–3a
removed the *reasons* gameplay had to write a physics-owned field: locomotion
composes through commands, teleport exists, kinematic bodies are gameplay-owned.
This catches the writes that happen anyway and turns a silent drop into a named
report — the phase, the entity, and the field.

| entity kind | position | rotation | scale |
|---|---|---|---|
| plain (no physics) | gameplay | gameplay | gameplay |
| `RigidBody` Static | **physics** | **physics** | gameplay |
| `RigidBody` Dynamic | **physics** | **physics** | gameplay |
| `RigidBody` Kinematic | gameplay | gameplay | gameplay |
| `CharacterController` | **physics** | gameplay | gameplay |

**Per field, not per entity**, and that is what makes it usable. An earlier draft
hashed one digest per entity, which would report a perfectly legal `scale` write
as a violation — and a watcher that fires on correct code gets muted, at which
point it is worse than nothing because it looks like coverage. `Scale` is not in
the `Field` enum at all, so it cannot be added back by accident.

Two rows differ from what the plan specified, both for reasons implementation
surfaced. **Kinematic is gameplay-owned** — the plan had it with Dynamic, but a
kinematic body's pose is by definition the one gameplay decides (BUG-0058). **A
character's rotation is gameplay-owned even though physics reads it** —
`pushEcsToPhysics` pushes it into `CharacterVirtual` and never reads it back
(BUG-0059); reading is not owning.

`ENGINE_TRANSFORM_AUTHORITY` is 2 in debug (records + one warning per
entity/field/phase), 1 in release (count only), 0 compiled out. The baseline is
re-based around every legitimate writer — teleport dispatch, the physics step —
and checked after `onUpdate`, `onPostPhysics`, `stepSpinners` and `onFrame`.

**What it cannot see, stated precisely.** A write *undone within one phase*. An
earlier draft claimed such a write "cannot alter the simulation's result"; that
is too strong — another system reading `Transform` mid-phase can branch on the
transient value. The correct statement is three instruments, not one: this
watcher sees **final-state ownership**, the determinism gate sees **observable
divergence**, and **neither** sees a transient read-back.
`transform_authority_test.cpp` §4 asserts the blind spot rather than leaving it
to be discovered.

Mutation-verified both ways. Dropping the re-baseline after the physics step
produces **12 false positives** in a session where physics is the only writer —
every falling body — which is precisely the failure mode that gets a watcher
switched off.

**Two spawns are now refused rather than half-working.** A `RigidBody` or
`CharacterController` on an entity **inside a hierarchy** is refused: a body
lives at world root, and while parented its world pose would be decided by the
parent and by physics at once, silently and continuously — the one rule the
previous draft admitted it could not enforce, because the watcher sees local
writes and not the world-pose change a parent induces. Refusal *is* checkable,
and it removes the desync class rather than documenting it; attachment belongs
to a constraint, which does not exist yet. That is a **choice, not prior art** —
this paragraph once said it is "what AAA engines do", an unverified appeal, and
the 2026-09-12 audit notes Godot allows parented rigid bodies. And an entity carrying **both** a
`RigidBody` and a `CharacterController` gets the controller; nothing prevented
this before and both write-backs fought over one `Transform` in query order.

`hashWorld` now hashes the **`ChildOf` target** (0 for none, so removal is a
change). A parent link decides the world pose while `Transform` stays
bit-identical through a reparent, so "the same local pose under a different
ancestor" was invisible to the gate. The `moves` and every other tier gained
parented entities under a rotated, **uniformly** scaled parent — uniform
deliberately, since a rotated non-uniform parent introduces shear that SRT
cannot represent, which would be a limitation of the representation rather than
a bug. All 12 pairs stayed green.

## The intent layer (`sim_intent.h`)

Stage 5, and the layer stage 1 deliberately **named without building** so that
`MoveContribution` would not be mistaken for it. Two records, two questions:

| record | what it holds | property | serves |
|---|---|---|---|
| `Intent` | what was **asked** | re-derivable | rollback, prediction |
| `SimCommand` | what was **decided** | replayable | replay, divergence reports |

Recording derived commands is enough for replay, because nothing is recomputed.
It is not enough for rollback: a correction changes the world state the AI
derived its contribution *from*, so the contribution has to be **re-derived**,
which means re-running the logic, which means having the logic's inputs.

**Intent is in the game's terms, not the device's.** Recording HID usages and
button bits would bake the current bindings into every stream — edit
`input.json` and yesterday's recording means something else — and would be
unusable by AI, which has no device. So intent carries `moveX/moveY` from the
action map, a look delta in raw counts (sensitivity stays a gameplay tuning
value), and action bitsets indexed by an **ordered declaration** the game makes
once. `ActionSet::declarationHash` is stored in every `RecordedTick`, so
replaying against a different list is a detected mismatch rather than a
controller acting on the wrong bits and being debugged as a logic bug.

That last sentence was true of the design and not of the code until
2026-09-10: the hash was computed and unit-tested for sensitivity to the list,
and then attached to nothing — `RecordedTick` held `{tick, intents, cmds}`, so
the bit indices in `held`/`pressed`/`released` were recorded with no record of
what they indexed. §5 of `sim_intent_test` now asserts the wiring rather than
the hash; dropping the field from the record reddens it.

**Sampled once per tick, inside the fixed step**, and that is the half that
closes stage 4's stated gap. `CameraLook` stopped the render-rate write reaching
hashed state and explicitly did **not** make look deterministic, because a
controller latched the device in `onFrame` — which runs *after* the fixed steps
— and fed the resulting heading into movement and raycasts. `onUpdate` therefore
saw one frame's accumulation at 1 frame/tick and two at 2. Sampling in the fixed
step makes a controller reading `intents()` tick-driven by construction;
presentation may still latch at render rate, which is the presentation split
applied to input. The sampler reads look from **its own queue** rather than
calling `consumeLook`, because that drains a single shared cursor and would
silently starve a kit that also calls it — `input_manager.h` states exactly this.

**Look is sliced by timestamp, like keys (WO-045).** The sampler used to diff
`lookTotal`, which grows at pump time, so in a catch-up frame the first step
took the whole frame's motion and the others took none. Now `InputManager`
keeps a tick-look queue: each accepted motion event with its time, on only
while a session runs with a local controller named (`syncTickLook`). A step
that is not the frame's last takes the motion stamped inside its window
(`takeTickLook(m_inputTickEndNs)`). The frame's last step takes everything
pumped, including motion after its boundary, which is exactly what diffing the
total gave. So an ordinary frame, and every cadence where a step ends its
frame, delivers the same look as before, and look stays late-latched.
`sim_clock_test` §3 pins it: (10,1) (20,2) (34,-1) across three steps where
the old code gave (64,2) (0,0) (0,0). During a replay the queue is emptied
unread each step.

Measured two ways. `tests/sim_intent_test.cpp` drives a real engine at both
cadences and compares the recorded streams byte for byte; the `input` tier in
`determinism_gate_test.cpp` does it through the **world hash** over 240 ticks,
so its A/B row reads as *the same mouse motion at two frame rates must simulate
identically*. That tier is what the gate's header promised since it was written
("the moment a tier reads input, ReplaySource is how to make it deterministic")
and could not have existed before this stage — the A/B comparison would have
diverged on the input itself.

**Two fixture defects worth recording, because both produced a green result for
the wrong reason.** The gate tier initially also ran the contribution driver,
whose Ability `Override` discarded the intent driver's Gameplay `Additive` — the
composition rule working as designed, silently neutralising the thing under
test; the tier stayed green under a mutation that samples per frame, and the
player ended at the *identical* position at both cadences. And the tier's first
fixture emitted one event per **tick**, so the tick's whole motion arrived on the
first frame and the first sample took all of it either way. Both are now
`moves = false` and motion split across the tick's frames, and the per-frame
mutation diverges at tick 0.

**A third, found 2026-09-10, and it is BUG-0060's own failure mode.** The tier's
non-vacuity check was `g_intentTicks > 0` — that an intent *existed*, not that it
carried anything. Measured: a mutation that zeroes the look channel leaves 960
empty intents, and zero equals zero at both cadences, so every assertion passed.
That is exactly the state BUG-0060 put a headless host in, and `sim_intent_test`
had already learned it the same day ("the property is trivially satisfied when
both are zero"). The gate tier now sums `|lookDx|+|lookDy|` and the Move axis and
asserts both non-zero; restoring BUG-0060's focus gate reddens both lines.

Driving the Move axis at all is new with it. The fixture fed only the mouse, so
`axis2("Move")` and the `actionDown/Pressed/Released` loop in `sampleLocalIntent`
were linked and never executed — the look channel reaches the sampler through
the tick-look queue (then `lookTotal`) and the action channel through the
action map, two paths, and
BUG-0060 killed both. Keys are driven on the tick's **first frame** only, which
is correct rather than a shortcut: a key is level-triggered, so unlike motion
there is no per-tick quantity to split, and both cadences fold the same edge into
the same tick's snapshot.

## The physics verbs (2026-09-13)

`Impulse`, `SetVelocity` and `Jump` were command kinds with no executor, and the
script surface called the backend directly — so a jump or an impulse never
reached the tick's command record, and a replay's command digest could not see
one. They now submit (the same `EntityId` requirement and fallback as `charMove`)
and execute in `dispatchMoves` in a **fixed phase order**: `SetVelocity`, then
`Impulse`, then `Jump`, then `Teleport`. The canonical sort decides
*determinism*; it does not decide *meaning*. `Impulse` is kind 2 and
`SetVelocity` kind 3, so sort order alone would let a velocity set erase an
impulse from the same tick — a knockback landing on the same tick a script sets
speed would simply vanish. `sim_command_exec_test` submits the impulse first on
purpose and asserts vx = 3 + 2.

`SetKinematicTarget` and `SetBodyType` are **RESERVED**: kept for the numbering,
refused by `Buffer::submit`. A kind nothing executes is a claim, and once a take
has been recorded the claim is in the wire format permanently; refusing them is
what makes *every command in a recorded stream was executed* true. Kinematic
bodies are already driven from `Transform` (stage 3a), and runtime body-type
switching is unimplemented.

Timing moved with it, and it is kit-visible: the verbs now land when the tick's
commands are dispatched rather than at the call, so `getVelocity()` later in the
same `onUpdate` reads the previous value.

**With no physics backend** (a headless tool, a film host that loads no
physics), `dispatchMoves` used to `return` before the teleport loop: every
accepted command was recorded and none executed, and a plain entity could not be
teleported although the code said it could. Every test of the path loaded
JoltPlugin, which is why it stood. Teleports now always move the `Transform`
(and `PrevTransform`), calling the backend only when one exists; movement and
the physics verbs are counted in `physicsCommandsUndeliverable()`. The old
`movesUnresolved()` is now `commandsUnresolved()` — it had counted the verbs and
teleports too since they gained executors. `sim_command_exec_test` §5.

## Takes: record a session, replay it, get the same world (`take.h`, R1)

The test the command architecture has named since its first stage — *record,
restore the initial world, replay, every per-tick hash matches* — was blocked
for five stages on a world restore that does not exist. **Replay turned out not
to need one.** It needs a *reproducible start*, and Snapshot Play already has
one: the scene snapshot it loads into a fresh world. A take keeps that string,
and replay loads the same bytes, so the two runs start from byte-identical input
— even an `EntityId` minted at random when the snapshot was taken cannot make
them differ. Rollback, which restores a *mid-session* state, still needs the
restore (R3).

A take records, per fixed step, the intents the **device sampler** produced —
the only input that is not derived — plus the tick's command digest and world
hash. `startReplay` starts a Snapshot session from the take's start with the
sampler off and the recorded intents fed in at the same point in the step, and
compares each tick. The two digests **localise**: commands differing first means
the logic decided differently; only the world hash differing means the same
decisions produced different state. `tests/sim_replay_test.cpp` drives a
character with a live device for 150 ticks through contacts and Jolt, replays
with no device to identical digests on every tick, and shows one mouse count
changed in one recorded intent diverging at exactly that tick, as a command
divergence. One count rather than one ULP, deliberately: the controller
multiplies the look delta into a yaw, and a one-ULP change can be absorbed by
that arithmetic.

**The rules a replayable session depends on**, stated rather than discovered:
- **Plugins and kits reset session state in `onSimulationStart`.** A member
  that survives from the recording session starts the replay where the
  recording ended.
- **Simulation code reads intents, not the device.** The sampler is off during a
  replay; a kit reading `engineActionDown` from `onUpdate` reads the live device
  and diverges. Not yet enforced. A kit *can* follow the rule: the appended C
  ABI group `EngineApiIntentV1` (`engineIntentDeclareAction`, `engineIntentGet`,
  `engineIntentSetLocalController`), the C API's `engGetIntent` (WO-111) and Lua's `e:intent()`, `e:intentDown(name)`,
  `e:intentPressed(name)`. Before it, the only input a kit could reach was the
  device, so the real game could not record a replayable take at all.
  `EngineIntent` is an out-parameter with a caller-set `structSize`; the host
  writes only what fits.
- **Kits declare actions in `onSimulationStart`**, so `startReplay` checks the
  take's action-list hash *after* the session has started (and stops it on a
  mismatch). Checked before, a kit's take was refused every time.
- **The action list is session-scoped** (2026-09-13). Names a host declares
  outside any session are a fixed baseline; names declared inside one are
  dropped at `stopSimulation`. Before this nothing cleared the list, so it grew
  with process history — a session declaring `Jump` followed by a kit declaring
  `Fire` and `Move` gave `[Jump, Fire, Move]`, Fire on bit 1 and a hash no fresh
  process reproduces, so the take could not replay in a new process. Clearing
  outright would have broken every host that declares before a session.
  `sim_intent_test` §6; removing the truncate reddens five assertions, and
  clearing instead of truncating reddens the baseline one.
- **Every action is declared by `onSimulationStart`.** A take carries one action
  hash, captured when recording starts and checked when a replay starts, so a
  name declared later (lazily, in `onUpdate`) is covered by no check — a replay
  declaring something else in its place would not be refused. `takeTick`
  compares the live hash with the take's every tick and warns once
  (`takeActionListChanged()`); comparing the hash rather than hooking a call
  sees every path — C ABI, Lua, a C++ host. A warning, not a refusal: declare
  only appends, so the recorded bits stay valid. `sim_replay_test` §5.
- **Lua declares with `Input.declareAction(name)`**, which returns the bit.
  Before it a Lua-only game could not give an action a bit at all, and
  `e:intentDown` returned false for every name. `sim_intent_test` §7.
- **The same binary.** The world hash is positional in the classification order
  (`sim_hash.h`), so a take verifies only against the build that recorded it.
- **Recording starts in a Snapshot session, before tick one** — both refused
  otherwise, because either would make the take's start a lie.

The format is binary with a length-and-digest trailer, so a truncated or
corrupted take is refused rather than replayed partially, and versioned with
`==` — a reader that does not know a version cannot know where its body ends.
Every padding field must be zero, so an accepted file re-encodes to exactly its
own bytes (two files never decode as one take). A take is untrusted input — it
is shared and attached to bug reports — so `fuzz_take_decode` generates takes,
truncates, flips bits, and mutates-then-re-signs bodies to reach the field
parser. A take whose ticks are not numbered 1..N is refused by `startReplay` as
malformed (`Divergence::Malformed` is the backstop), and the runtime's local
controller is restored when a replay ends.

**Memory.** A take's intents live in one array, each `Tick` naming its run by
offset — the first cut gave every tick its own vector, one allocation per fixed
step for the whole recording, all filed under `Tag::Core`. Recording reserves a
minute up front and grows geometrically past it; every take allocation is
`mem::Tag::Replay`, scoped to the appends only (never around `hashWorld`, whose
scratch would read as take growth). The tick's command and intent buffers and
the command ring are `mem::Tag::Sim`, tagged on the growth path only. The ring
also used to rebuild each slot from a brace-initialised temporary — two fresh
vectors per tick — and now `assign()`s into the slot's capacity.
`sim_replay_test` §2b asserts zero `Replay` and zero `Sim` allocations across
100 warm recorded ticks, and that both tags hold live bytes.

**Proven across processes**, not only within one: `sim_replay_test` §3b writes
the take to a file and re-invokes itself as a child with an empty edit world,
no device, no declared actions, and a controller reading intents only through
`engineIntentGet` — and the child reproduces all 150 ticks.

**What this substrate gives, and what it does not.** Replay — *same initial
state + the same recorded commands ⇒ same result* — is served by recording
derived commands, because nothing is recomputed. **Rollback is not**: it restores
a *corrected* state and runs the logic forward again, so a `MoveContribution` the
AI derived from world state the correction just changed has to be **re-derived**,
not replayed. That needs an input layer (player/AI intent) above this one, which
is named in the header so `MoveContribution` is not mistaken for it. For the same
reason `Source::Correction` is reserved and unusable: a server correction
replaces state at tick N and re-simulates from saved inputs — it does not compose
inside one tick's stream, and modelling it as a high-priority command would
produce something that looks like it reconciles and does not.

### What the gate has closed, and what it still cannot see

All five tiers and both comparisons are in the **gating `unit`** lane as of
2026-09-08 — the three causes it found (Spinner, the animator, contact
ordering) are fixed and pinned. `--gating` promotes automatically as `kKnown`
rows are deleted; a `kExpectGating` count guards the reverse, so adding a row
to quiet the gate fails the test until someone changes that number on purpose.

It still measures **ECS-observable** determinism only. `JPH::PhysicsSystem`,
`lua_State` and `AnimatorSystem::m_contexts` are hashed only through their
consequences. The fixed step reads no clock (WO-043): its input windows come
from the frame's pump time, and a take replays the per-tick intents those
windows produced.

### Two things a harness driving this loop must know

* `tick(float)` **already calls `tickSimulation`** (`runtime_frame.cpp`). Calling
  both — which `sim_world_test.cpp` and `soak_engine.cpp` do — advances the
  accumulator by 2x dt per iteration.
* In `SimMode::InPlace` the animator advances in `tickSystems()`, which
  `tickSimulation` never reaches. A harness driving `tickSimulation` alone
  animates nothing.

## Invariants
- One `EngineRuntime` per process. Not thread-safe; tick on the main thread.
- bgfx runs single-threaded (`renderFrame` called before `init`).
- GPU uploads must happen on the main thread (drain queues, not workers).
- Since G1a the asset path names no graphics API: staging and handle creation go
  through `render/gpu.h`, and `AsyncLoader`'s `MeshGPUData`/`TextureGPUData`
  carry an opaque `gpu::Blob*` rather than a backend memory type. A texture's
  format is checked with `gpu::textureFormatSupported()` on the WORKER, before
  the staging memcpy — refusing later would strand the payload for the process
  lifetime (`render/gpu.h`).
- `RuntimeContext` raw pointers are wired in `initSystems` — all non-null
  after a successful `init()` except `assetLib` when `openAssetDatabase=false`.

## Project Lifecycle
A project can open at init (`cfg.projectRoot`, or auto-detect of the
last-opened project) or later via `openProject(root)` — the editor hub boots
with `cfg.autoDetectProject = false` and opens the picked project afterward.
`openProject` loads project.json, opens + scans the asset database, points
AssetService/SceneService at the project, and retitles the window
(`IPlatform::setTitle`). `hasProject()` reports the current state.

## Providers (`provider_registry.h`, WO-076, WO-086)
The runtime holds the provider registry (`providerRegistry()`): kind, name,
factory. `init()` registers the runtime's own renderers (those its target built,
`engine_providers_built.h`). Once the platform has started it **resolves the
project's choice for this machine** (`resolveProviderChoices`, through
`project/provider_resolve.h`, the same function `engine_build` runs). The
target is this platform, as `client`, or as `server` when this is a server
build or the platform cannot render, in which case the `display` fact is false
too. The engine's default `"renderer": {"default": "forward-bgfx", "server":
"none"}` gives a headless run no renderer; a project that insists on one is
refused by name. `EngineConfig::providerOverrides` are part of the input, and
the choice is resolved again after every project load. Why a choice was refused
is `bootError()`; the last resolution, as a table, is `providerResolution()`.

**A shipped player resolves nothing** (`ENGINE_PROVIDERS_FIXED`): `engine_build`
chose for the target and built exactly those providers. The runtime takes that
choice, then the overrides, and the registry checks them.

**A failed `init()` undoes itself** (`abortInit()`, BUG-0076): `shutdown()` is a
no-op for an engine that never finished init, so every failure after the first
side effect removes the profiler channels, stops the job pool and shuts the
platform down. Physics, scripting and audio come from the build's list in
`src/plugins/`, which sits above the runtime: `addProviders()` there registers
them and checks the resolved names. The runtime never includes `src/plugins/`
(audit LAYER-06).

**Destroying the engine shuts it down** (BUG-0103): `~EngineRuntime()` calls
`shutdown()`, which is idempotent. It was `= default`, so a host that returned
early without `shutdown()` left the job pool running into static destruction
and ended in std::terminate. `runtime_raii_exit_test` holds it.

## Simulation Lifecycle
`startSimulation(InPlace|Snapshot)` / `stopSimulation()` / `tickSimulation(dt)`.
InPlace simulates the runtime's own world (game: boot = play). Snapshot
serializes the world and simulates a fresh copy (editor Play; Stop restores
the editing world untouched). `simWorld()` returns whichever is active.
The game-facing `tick(dt)` overload runs systems + simulation + a primary-
camera render to the backbuffer (`renderToBackbuffer`, invalid FB target).
Each fixed sim step opens with `EventSweeper::sweep` (`event_sweeper.h`) —
ages every `events::declare`'d component so a message is observable for a
full tick regardless of plugin order — then the interpolation snapshot,
`beginTick`, and the update/physics/post broadcasts. `stopSimulation` calls
`m_eventSweeper.reset()` alongside the other cached-query releases before the
sim world is destroyed (query-outlives-world crash class).

Services (`scripting/script_services.h`: IPhysicsService, IAnimService) take
an explicit `(flecs::world&, flecs::entity_t)` rather than a world-bundling
`flecs::entity`. ScriptHost splits the pair at the boundary from its bound
`m_world`; its public API, the C API, and Lua keep `flecs::entity`.

## Kits (project plug-ins)
Kits are reusable C++ gameplay systems built ON the engine (FPS controller, IK,
water, ...), each its own repo. A project lists them in `project.json`'s `kits`
array (parsed eagerly into `ProjectContext::kits`); the code loads LAZILY.
`KitHost` (`kit_host.h`) is owned by the runtime and driven by the simulation
lifecycle: `start()` dlopens + attaches manifest kits inside `startSimulation`
(before the SimStart broadcast), `poll()` hot-reloads any changed `.so` in
`tickSimulation`, `stop()` detaches + dlcloses them in `stopSimulation` (after
the SimStop broadcast). Loading defers to Play because kits are *simulation*
plugins — while not playing, no `.so` is held open, so kits rebuild freely.
Manifest `"requires": [names]` orders loading (topological sort in `start()`;
ordering ONLY — kits never link each other's code; unknown deps warn, cycles
fall back to manifest order). Single kits can be unloaded/reloaded mid-play
(`unloadOne`/`loadOne`, surfaced as Plug-in Manager buttons via
`EngineRuntime::kitLoad/kitUnload`); a mid-play load runs its own
`onSimulationStart` since the broadcast already fired.
The dynamic-library load + ABI gauntlet is shared with `engine_host` via
`module_loader.h` (`ModuleLibrary` + `GameModuleAdapter` + `ModuleWatcher`);
the loader is cross-platform (dlfcn on macOS/Linux, the Win32 loader on
Windows behind a small `libOpen`/`libSym`/`libClose` shim — `libClose` is
deliberately never called; see the graveyard note below). Hosts that dlopen
modules need `ENABLE_EXPORTS` so kits resolve engine symbols (engine_host,
editor). A shipped game instead LINKS the kit library and registers the plugin
directly — no manifest, no dlopen.

**C kits (WO-094).** A manifest kit may also be a C module (`eng_module.h`):
a shared library exporting `engModuleEntry`, built against `include/eng/`
only. `ModuleLibrary` sees that export and hands the library to a
`CModuleFactory` instead of the C++ gauntlet, and that factory comes from the
C API (`engInternalHostCModules`, `src/capi/eng_kits.cpp`): the runtime cannot
call the C API itself, which depends on it. The editor and `engine_player`
install it; a host that does not (engine_host, a bare `EngineRuntime`) refuses
a C module by name. The plugin it builds runs the module in the simulation's
C world, shared by every C kit and the program's handle: `on_world_start` at
the plugin's `onSimulationStart`, `on_world_stop` at its `onSimulationStop`,
and then every system and query the module made is destroyed, so a reload, a
mid-play load or the next Play never finds the old code's systems still
running. `c_kit_host_test` loads the C combat kit and a counter fixture this
way. Its kits reach the engine (`engGetWorldEngine`): the program's, or in the
editor a stand-in that owns no frame and no window (`eng_kit_engine_test`).
When nobody runs in a C world any more it ENDS: what it held in the
flecs world goes, and every call on it is refused by name. The `EngWorld`
itself is freed only once every kit that saw it has unloaded, because a kit's
handles (a C++ kit's `eng::Query` member, say) are ended by its destructor at
unload, after its stop (BUG-0101).

## Public API
`include/engine/*.h` umbrella headers are the supported surface; consumers
link the `engine::runtime` alias target. `samples/minimal_game` is the
living proof that the API builds a game with no editor code.

The flat C API (`engine/engine_api.h`, impl `scripting/engine_api.cpp`) is the
*one doorway* kits/modules/Lua call — input, time, entities, transform,
physics, audio, assets, scenes, cursor, plus the **editor-UI facade**
(`engineUi*`). UI calls route to a host-registered `EngineUiBackend` (the editor
provides one over ImGui); with no backend (engine_host / headless) they no-op,
so a kit's `onEditorUI()` is safe everywhere. Full reference: `docs/guides/engine-api.md`.

## Distribution
Two supported modes:
- **Vendored**: `add_subdirectory(engine)` + link `engine::runtime`.
- **Installed**: `cmake --install build --prefix <sdk>` produces a
  relocatable SDK (lib/ archives, include/ headers, bin/engine_cook,
  lib/cmake/EngineRuntime). Consumers `find_package(EngineRuntime)`.
  The config replays the bundled libraries' INTERFACE_COMPILE_DEFINITIONS
  (EngineRuntimeDefinitions.cmake, generated at build time) — Jolt traps
  (SIGTRAP) at runtime if consumers compile with mismatched JPH_* defines,
  so never hand-trim that list.
  The window backend comes with it (`EngineRuntimeBackend.cmake`): a GLFW SDK
  bundles `libglfw3`; an SDL3 SDK has SDL's own install beside the engine's
  (`lib/cmake/SDL3`, built from the vendored `third_party/SDL`), and the config
  links `SDL3::SDL3-static` from there, frameworks and system libraries included.

## Accepted Tradeoffs (reviewed, kept deliberately)
Documented so these don't get re-litigated from scratch — each lists the
trigger that would revisit it:
- **EngineRuntime as composition root** — it owns everything by design;
  the rule is "wiring lives here, logic lives in subsystems". Revisit if
  runtime.cpp grows real logic.
- **RuntimeContext service locator** — raw-pointer service bundle trades
  explicit dependency declarations for simplicity. Misuse is mitigated by
  lifecycle guards (init/attach/tick order is enforced with loud errors).
- **Single-threaded frame orchestration** — Jolt parallelizes internally,
  asset decode is off-thread; the frame itself is mostly sequential. PARTIALLY
  RETIRED 2026-08-04: renderer extraction now runs on `engine::jobs`
  (`jobs::parallelFor` over archetype chunks — see `src/render/renderer/extract.cpp`),
  which was this tradeoff's stated trigger. The rest of the frame is still
  sequential, and the next candidate turned out not to need threading at all:
  `Sim.prevSnapshot` went from 12.7 ms to 0.63 ms per step at 50 000 objects by
  doing per-archetype work instead of per-entity structural ops (issues.md H.0).
  The lesson both share: reach for the query shape before reaching for cores.
- **Declared writes, for the change stream (WO-072).** The runtime's own
  in-place writers mark what they write (`components/change_stream.h`):
  `Sim.prevSnapshot` marks only the PrevTransform rows whose history moves
  (`samePose`), so a resting scene reports nothing; `stepSpinners` marks every
  spinner; a teleport marks its Transform and PrevTransform; `script_host`'s
  `teleport` and `entitySetMaterial` mark theirs. Each is one null check when
  nothing subscribes.
- **Snapshot play mode via full serialization** — editor-only cost.
  Trigger: noticeable Play-button latency on large scenes.
- **Input singletons + single window** — InputSystem/InputMap are global,
  digital-only axes, linear action lookup (N≈6, hash-keyed). Key/MouseButton
  are engine-owned constants (GLFW-free header; backend static_asserts the
  values). Triggers: gamepad support (analog axes), multi-window editor.
- **ScriptHost as THE gateway** — one deliberately-monolithic stable
  surface shared by Lua/C API/future C#. Keep it minimal; never split it
  per-domain (that relocates coupling without removing it).
- **Per-world query caches** (WorldQueryCache) — queries against the sim
  world are cached and MUST be reset when that world dies; the runtime
  resets its own (and renderer/animator) in stopSimulation.

## Layering
Four libraries (WO-017):
- `engine_core` (`engine::core`): the GPU-free layer underneath: memory, the
  tick command record, project scaffolding, the stb/cgltf decode TUs. Links
  assetlib and ozz; no bgfx, no GLFW, no Jolt/Lua, **no cook stack**.
- `engine_cooking` (`engine::cooking`, dev trees only): the cookers, the
  import front ends, the encoders, package closure. Links `engine_core`,
  Assimp and bimg's encoders. `engine_cook`, `engine_cook_worker` and
  `engine_build` link it alone.
- `engine_runtime`: `engine_core` plus the graphics/platform/plugin stack.
  It reads cooked content only, in every build: the player and the server
  link it and nothing below. `player_has_no_cook_stack` checks the binaries.
- No source import at all (WO-018). WO-017 had moved the AsyncLoader and
  the runtime glTF/Assimp importers into a dev-only `engine_source_import`
  library; WO-018 deleted the importers and made the AsyncLoader
  cooked-only, back in `engine_runtime`. A missing cook is a request to an
  `ICookRequests` (`assets/cook_requests.h`): the editor's `CookService`
  answers it, everything else reports "not cooked". Until WO-017
  `EngineRuntime::init` registered the importers in every dev build, which
  is how `engine_player` carried Assimp and every encoder (33.6 MB; 24.4 MB
  without).

Keep new sources on the right side: data processing with no bgfx/GLFW goes
in `engine_core` if a shipped game needs it, `engine_cooking` if only a cook
does.

## Kit images: the graveyard, and what a shipped game pays for it

`ModuleLibrary::unload()` releases contracts and calls the module's own destroy,
then **parks the image in a process-lifetime graveyard — it is never unmapped**,
on either platform. `libClose` exists as the symmetric half of `libOpen` and has
no callers. The reason is in `tests/kit_lifecycle_test.cpp`: kits register flecs
component hooks (ctor/dtor template instantiations compiled INTO the kit), a live
world keeps those pointers, and dlclosing made "unload a kit mid-play, resume,
shoot" jump into unmapped memory. This is the Unreal hot-reload model, and vCAD's
plugin contract reaches the same conclusion from the same kind of crash
(`docs/architecture/kit-abi-lessons.md`).

**What that costs, stated correctly.** A previous version of the comment claimed
shipped games statically link kits and never take this path. They do:
`engine_build` assembles `dist/kits/` from real kit binaries and rewrites
project.json to point at them. The honest accounting is:

| | editor | shipped player |
|---|---|---|
| mapped images retained | one per reload — unbounded by design, the price of iteration | one per kit, bounded; `startSimulation`/`stopSimulation` run once each |
| startup copy of every kit binary | needed — `dlopen` caches by inode, so a rebuild must overwrite the file while the old image is mapped | **not needed**, and now skipped |
| temp file left per kit on exit | dev machine | **none**, now that the copy is skipped |

`KitHost::setReloadPolicy(Reload::Never)` is what removes the last two, and
`engine_player` sets it. It also **turns the watcher off**: `KitHost::poll` runs
from `tickSimulation` in every build, so a shipped player was `stat()`ing every
kit binary every 250 ms forever, looking for a rebuild that cannot happen — and
keeping a live reload path that would fire if an installer, a sync client or an
antivirus scanner touched the file. The stat cost is negligible; a released game
being able to swap a kit mid-play is the actual problem. The default is `Allowed`, deliberately: a host that
forgets to opt in loses a little launch time, where the opposite default would
silently break hot-reload in the editor.

The one case that CAN grow during play is a game calling `kitLoad`/`kitUnload`
itself (the editor's Plug-in Manager does). Each cycle is one temp copy plus one
permanently mapped image, so a game exposing kit toggling to players should not
do it per level transition.

**Standard headers are declared explicitly here, not inherited.** libc++ (macOS)
pulls much of the standard library in transitively and libstdc++ (Linux) does
not, so a file using `std::memcpy` with no `<cstring>` or `std::string` with no
`<string>` builds on the development machine and fails on every Linux leg. That
cost three CI round-trips one error at a time, because a build stops at the first
failure. `scripts/check_std_includes.py` now finds them all in one local pass and
runs as the `std_includes` unit test — it caught two of its author's own the
moment they were written.

**2026-11-14.** `AsyncLoader::dispatch` submits to the job system's I/O lane
(`jobs::runIo`): a load reads files, and a pool worker blocked in a read is a
core the frame does not have. Requests were already chained one at a time, so
the lane's few threads lose no throughput.
