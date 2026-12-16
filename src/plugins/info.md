---
status: as-built
tier: working
verified: 2026-12-16
covers:
  - src/plugins/
tests:
  - tests/providers_test.cpp
  - tests/stress_physics.cpp
  - tests/script_time_limit_test.cpp  # a call that runs too long is stopped
  - tests/determinism_gate_test.cpp   # the physics tier pins the contact sort
  - tests/collision_events_test.cpp   # contacts reach scripts; no archetype churn
  - tests/script_physics_scope_test.cpp  # raycast length; parents set between script scopes
  - tests/script_sandbox_test.cpp  # files a script may open; what scripts share is read-only
  - tests/physics_authority_test.cpp  # kinematic movability, character rotation, teleport
  - tests/physics_capacity_test.cpp   # nothing until content; grows; events survive a rebuild
---
# Plugins

## Purpose
Engine subsystem implementations behind the `IEnginePlugin` interface
(`src/runtime/plugin.h`): physics, scripting, audio. Registered with the
runtime's `PluginRegistry`. Which ones is project data: `stock_providers.cpp` is
the build's one list (kind, name, factory, registered by explicit calls), and
`addProviders()` (`stock_plugins.h`) adds the chosen ones or refuses an unknown
name by name (WO-076). Every kind has a `none` provider, audio included
(`null_audio_plugin.h`). Each provider has a manifest beside it,
`<kind>-<name>.provider.json`, and is registered only where CMake built it
(`engine_providers_built.h`; [provider-manifest.md](../../docs/reference/provider-manifest.md),
WO-085). Jolt and miniaudio are linked through their provider's INTERFACE
target, not by the runtime itself.

**Providers are kept apart** (WO-087). The registry creates each with one
`providers::ProviderContext`: the project's roots, the runtime's ScriptHost,
the engine's debug-draw collector and mesh bounds (`EngineRuntime::meshBounds`). Beyond that a provider uses only core's
services (mem, jobs, the log). Audit rules PROV-01 and PROV-02 check that no
provider includes another provider's files or the runtime's internals.
`JoltPlugin::setDrawBodies` draws body bounds into the engine's collector,
whichever renderer runs. The SDK's documented direct form
(`std::make_shared<LuaScriptPlugin>()`, `include/engine/plugins.h`) still works:
made with nothing, a provider takes the same few things from the `RuntimeContext`
it is attached with.

## Plugin vs Kit (same interface, different deployment)
`IEnginePlugin` is just the lifecycle hook — both built-in subsystems and
external Kits implement it. They differ only in *where they live and how they
load*:
- **Plugin** (this directory) — ships in-tree, compiled *into* `engine_runtime`,
  registered statically at boot.
- **Kit** — its own repo, compiled as a `.so` module, loaded dynamically from
  `project.json` at Play by `KitHost` (`src/runtime/kit_host.h`) over the
  module contract `include/engine/game_module.h`.
Both run through the same `PluginRegistry` broadcasts.

## Rules
- `onAttach(RuntimeContext&)` — capture services, allocate global state.
  The game world does NOT exist yet.
- Game-world pointers are valid only between `onSimulationStart` and
  `onSimulationStop`.
- Per-frame order is guaranteed: `onUpdate` (all plugins) → `onPhysicsStep`
  (all) → `onPostPhysics` (all).
- Editor UI goes through `IEnginePlugin::onEditorUI()`, drawn with the
  `engineUi*` facade (`include/engine/engine_api.h`) — never ImGui directly.
  The editor registers an ImGui backend; hosts without a UI surface no-op. This
  keeps plugins/kits free of any ImGui/editor dependency (works in `engine_host`
  too). (`IEditorPlugin` is retired.)
- A plugin resolves content against the PROJECT's roots, never the working
  directory. With no project (a code-first C API engine, a test, a tool) there
  is no content: the Lua plugin runs no autorun scripts then. Its empty roots
  used to make `scripts/autorun` a relative path, so any program started from a
  folder holding one ran it (WO-070; `eng_step_test` §2b).
- What all scripts share is guarded in our Lua (`lockShared`, `lua_guardtable`): the
  library tables and `eng` are read-only, the engine's globals cannot be replaced, and the
  metatables of strings and the globals are locked (WO-108). Every file a script
  names is checked by `ScriptHost::refuseFile` (`script_paths.h`) where its service looks. The
  project's and each service's folder are resolved once, not per call: a name that is not there
  costs one `lstat`, one that is a `realpath` more (a script asking a million times took 82 s, now 22).
  Each path's answer is kept for the frame (at most 100 ms without frames, 4096 names): a
  file system query is far dearer on Windows, where a script asking for one mesh 4000 times
  a frame passed 240 s (WO-157).
- `eng` in every script is the C API (`src/capi/eng_lua.cpp`, DR-0028): `eng.createEntity` is
  `engCreateEntity`, generated from `include/eng` (`scripts/gen_lua_eng.py`; ctest `lua_eng_current`
  fails on a function neither bound nor excluded with a reason). Installed through
  `ScriptHost::setLuaLibrary` (the host calls `engInternalHostLua` before attaching plugins) before
  `lockShared`, so it is read-only; its world is taken at the first call of a Play and let go at the
  stop. It is the only API: the hand-written tables (`World`, `Input`, `self.entity:`…) were retired
  on 2026-12-05. Entities are integers, so each Play gets a fresh Lua state (opened at
  Play with the session's seed, WO-143, closed at the stop): no handle outlives its Play, as the old entities' epoch stamps ensured.
- A script given mid-Play (a spawned template, a clone) starts at the next update, and one
  removed gets `onDestroy`: an observer on `ScriptComponent` notes it (BUG-0286).
- `eng.setEntityParent` checks cycles against the parents the scripts queued in this scope
  (`ScriptHost::pendingParents`), as kits' calls do against the world's own (BUG-0236).
- Lua scripts load as text only: Lua does not check bytecode (BUG-0164; WO-068
  will let the shipped game load its own cooked chunks). A call the time limit
  stopped stops its script even if the script caught the stop (BUG-0165). Weak
  keys alone are strong in our Lua (BUG-0166, `third_party/lua/ENGINE_CHANGES.md`).
- Each script scope ends with `ScriptHost::endScriptScope`, which drops the
  parents the scripts queued: kept, they went stale when anything else
  reparented, and a cycle check trusted them (BUG-0167).

## Who may move a physics entity (2026-09-09)

Stage 3a of the command architecture closed three defects that a
Transform-permission model could not have reached, because each was a *missing
operation* rather than an unauthorised one.

**`pushEcsToPhysics` carries the two things physics does not own into the
backend.** Since WO-074 part 2 it runs once a frame, before the substeps. The
provider KEEPS a kinematic target until it changes and drives every substep to
it, which is the per-substep push below moved inside the provider. The
overshoot argument still holds there.

- **Kinematic bodies are driven from the ECS `Transform`** via `MoveKinematic`
  (BUG-0058). Nothing in the tree had ever driven a kinematic pose — no
  `MoveKinematic`, no `SetPositionAndRotation` — so moving platforms, lifts and
  doors were unbuildable, silently. Per *substep* and not per call: MoveKinematic
  reaches its target by setting a velocity over the substep's dt, so pushing once
  and stepping four times would overshoot by three. `MoveKinematic` rather than
  `SetPosition` because the implied velocity is the point — it is what pushes
  dynamic bodies riding the platform.
- **A character's ECS rotation is pushed into `CharacterVirtual::SetRotation`**
  (BUG-0059). The controller holds its own `mRotation` feeding
  `GetWorldTransform`, `GetTransformedShape` and the shape offset, and nothing
  had ever set it: the visual turned and the capsule did not. Pushed **in** and
  never read back, so rotation stays gameplay-owned and kits are unaffected.
  **Only the turn about the controller's up axis is pushed** (the swing-twist
  twist about `GetUp()`), and the first version got this wrong: it pushed the
  full rotation, so a player looking up tilted its own collision capsule and
  clipped its head through walls. A character body is upright by design; pitch
  and roll belong to the camera. See BUG-0059's follow-up.

**`writeBackTransforms` now returns for anything that is not `Dynamic`.**
Kinematic is gameplay-owned in *both* directions — writing the physics pose back
would round-trip gameplay's own value through a velocity integration that does
not land exactly on its target (measured: 5.0 comes back as 4.99999952). The
plan's authority table had Kinematic as physics-owned; implementing it is what
showed that was wrong. Decision record: DR-0001.

**A marked write (WO-072).** `writeBackTransforms` and
`writeBackCharacters` still write every pose, but report to the change stream
only the bodies whose pose MOVED. A sleeping body's pose does not, so resting
bodies are not reported and the renderer re-uploads nothing for them
(`change_stream_test` §6, which turns red if the mark is removed). Writing
every body is kept because a sleeping child's local pose depends on a parent
that may move.

**Teleport is the pose change gameplay *is* allowed to make** (BUG-0057). A raw
`Transform` write on a dynamic body is still discarded, deliberately — physics
owning the pose is what makes the simulation single-authority — so the fix was to
give the intent a name rather than to let the write through. `Cmd::Teleport` is
atomic across three things a Transform write cannot coordinate: the body pose,
the ECS `Transform`, and `PrevTransform`. That last one matters more than it
looks: `PrevTransform` is snapshotted at the top of the fixed step, so without
moving it the renderer interpolates across the gap and draws the entity *sliding*
to its destination. Velocity is cleared in both branches, and the character
branch subtracts `footOffset` because a `CharacterVirtual`'s reference point is
the feet.

Reaches Lua (`eng.teleport`, `engTeleport`) and the C++ `ScriptHost`. **Not the frozen C
ABI** — `EngineApiPhysicsV1` is layout-frozen, so a native kit cannot teleport
until `EngineApiPhysics2V1` is appended in stage 3b.

**2026-11-14.** The audio device start runs on the job system's I/O lane
(`jobs::runIo`), not the pool: it blocks for about half a second in the OS.

Decision: capacity grows with content (DR-0011).
