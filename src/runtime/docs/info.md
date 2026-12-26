---
status: as-built
tier: hardened
verified: 2026-12-26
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
  - tests/nav_test.cpp                # a saved mesh: loads the same, refuses and survives a fuzz
  - tests/scene_change_test.cpp       # the next area: a scene changed in Play, in place, from a system
  - tests/prev_snapshot_test.cpp
  - tests/sim_purity_check.cpp
  - tests/soak_engine.cpp
  - tests/runtime_headless_torture_test.cpp   # staging counted, PrevTransform under random writes; stress
  - tests/capi_headless_torture_test.cpp      # a headless C API engine abused; stress lane
---
# Runtime Core

## Purpose
The engine SDK's core: owns the platform (OS window), the ECS world, all
content registries, the renderer, plugins, and the frame loop. A game links
`engine_runtime` and uses this subsystem as its entry point — no editor code
required.

## Frame Loop
The runtime owns the loop skeleton; apps supply the body:
```
engine.run([&](float dt) { ...; engine.tick(dt, view, proj); ... });
```
`frameBegin(dt)`: pace (a wait on events while unseen) → poll events → resize →
clamped dt (≤50ms) → drain async GPU uploads. The frame still runs while the
window is unseen, so the simulation keeps its rate; `canPresent()` says whether
to draw, and `frameEnd(present)` presents (`bgfx::frame()`) only when it can.
`run()` does exactly that. `tick()`: gameplay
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
lists without presenting). `simulationTicks()` counts fixed steps. `setSimulationPaused` stops them (`engSetSimulationPaused`): the frame goes on, input is folded per frame as with no simulation, and the look the step would take is dropped.
`primitiveMesh(name)` hands the C API a built-in mesh's handle (its
`engGetPrimitiveMesh`) without it including `src/render`; headless too, where a
primitive has its bounds and no GPU buffers. Behind the renderer contract the boot turns `AssetService`
uploads off before the first load: every load keeps a record and no GPU object (`Texture::live`), and a
scene's streamed mesh is its cooked file loaded through the service (`sceneAssetsFor`).
A cooked mesh loaded now and one requested in the background share one record: both key the file with
`/` separators, as Windows hands one path both ways (`renderer_driver_test`, WO-157).
`assetService().addStandardMaterial`
is `engCreateMaterial`'s: a material from a colour, no project, no simulation.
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

**The session's seed (WO-143).** `startSimulation` draws one, logs it and gives it to the
ScriptHost before anything starts; `setSimSeed` fixes it; a take records it. The gate compares
each tier with the same run in another process, under another project path. In the world it is
`SimRandom` (`components/sim_random.h`): `engRandomFloat`'s streams, and where the world's handles
are counted from. `startSimulation` refuses a world with a component type nobody classified.
Entities count from a fixed id (`startGameIds`), so they do not depend on the engine's own types.
What is promised, and which test holds it: DR-0047.

The contact stream is classified too (WO-052): `ContactStream`, a world
singleton, is hashed record by record in its stored order, and each body's
`CollisionEvents` counts into it. Contacts reach a component, so they are in
the window.

The lane is `determinism`, **non-gating on purpose**: it reports divergences the
engine currently has. It exits non-zero only on an *unexpected* one, so a red
step means something new rather than the same known state.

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

## Invariants
- One `EngineRuntime` per process. Not thread-safe; tick on the main thread.
- bgfx runs single-threaded (`renderFrame` called before `init`).
- The transform-authority watcher runs in debug builds only: release compiles it out (`ENGINE_TRANSFORM_AUTHORITY` 0).
- A frame is presented at the end of its own render (`BGFX_RESET_FLIP_AFTER_RENDER`), so the still-frame check (`still_frame.h`) needs no extra frame after the last change. A running world is drawn only while something moves: a step is no reason, a reported change or an interpolation in flight is.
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
Bindings come with the project's input.json; a C API program with no project
gets the default actions in memory (BUG-0248), the editor hub none.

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

**Destroying the engine shuts it down** (BUG-0103): `~EngineRuntime()` calls `shutdown()`, which is idempotent. It was `= default`, so a host that returned early without `shutdown()` left the job pool running into static destruction and ended in std::terminate. `runtime_raii_exit_test` holds it.

**Shutdown lets go of every file it opened**: the asset database (`registry.db` and its `-wal`, `-shm`) is closed and this runtime's share of the content packs released (`content::MountHold`: the last owner closes them) in `shutdown()`, not at destruction. Windows refuses to delete an open file, so a host that removed a project folder after `shutdown()` failed (WO-157). Every thread that reads through the mount stops before it is released: the job pool and its I/O lane, and the asset service's own load thread (`AssetService::stopWorker`; it was joined at destruction, after, and a load in flight read the mount as it was cleared: BUG-0316, `asset_worker_shutdown_test`).

## Simulation Lifecycle
`startSimulation(InPlace|Snapshot)` / `stopSimulation()` / `tickSimulation(dt)`. InPlace simulates the runtime's own world (game: boot = play). Snapshot serializes the world and simulates a fresh copy (editor Play; Stop restores the editing world untouched). `simWorld()` returns whichever is active. The game-facing `tick(dt)` overload runs systems + simulation + a primary- camera render to the backbuffer (`renderToBackbuffer`, invalid FB target). Each fixed sim step opens with `EventSweeper::sweep` (`event_sweeper.h`) — ages every `events::declare`'d component so a message is observable for a full tick regardless of plugin order — then the interpolation snapshot (a camera keeps no PrevTransform, BUG-0297), `beginTick`, and the update/physics/post broadcasts. `stopSimulation` calls `m_eventSweeper.reset()` alongside the other cached-query releases before the sim world is destroyed (query-outlives-world crash class).

Scenes loaded while a snapshot runs go into its world: `SceneService::
enterWorld` at the start sets the edited world's scenes aside, and the
snapshot itself becomes a loaded scene (`adopt`); `leaveWorld` at Stop
releases what the session's scenes took and brings them back (BUG-0265).
`changeScene` (`engChangeScene`) is the next area: the next scene is loaded,
then every other is unloaded, the starting one included, and the next one's
navigation mesh loaded, or none. What the game made itself stays: its player,
and what he carries (`scene_change_test`; the game: `last_rotor_kit_test`).

A host may say where the player starts (`setPlayStart`, the editor's Play
from Here): the next `startSimulation` takes it for its session, a chosen
entity mapped to its snapshot copy by stable id, and `stopSimulation` forgets
it. The game asks with `engGetPlayStart`; without one, NOT_FOUND.

A simulation starts with the scene's navigation mesh (`loadNavMesh`, before
the kits start): the first `core.NavMesh` with a mesh is decoded and checked
(`NavService::valid`: every count, size and index Detour follows, since the
bytes come from a file) and becomes the world's, so `engNavReady` is true with
no `engNavBuild`; a mesh stale against the static bodies loads with a
warning. The bake is `nav_bake.h`, shared with the editor: static, non-sensor
bodies at the root. NavService answers no path for a point beyond its search
box's reach of the mesh, before Detour turns it into a tile index (BUG-0264).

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

## Layering
Four libraries (WO-017):
- `engine_core` (`engine::core`): the GPU-free layer underneath: memory, the
  tick command record, project scaffolding, the stb/cgltf decode TUs. Links
  assetlib and ozz; no bgfx, no SDL, no Jolt/Lua, **no cook stack**.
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

Keep new sources on the right side: data processing with no bgfx/SDL goes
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
