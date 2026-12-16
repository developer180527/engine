---
status: unreviewed
---
# Scripting API Reference

Scripts have one API, `eng`: the engine's C API (`include/eng/`), generated
into Lua from the headers (`scripts/gen_lua_eng.py`). What C can do, a script
can, except the program's own lifecycle, raw pointers and other threads
(EXCLUDED in the generator gives each reason).

## Script lifecycle

A script returns a table of methods. Each entity with a `ScriptComponent` gets
its own instance (state lives on `self`); `self.entity` is its entity.

```lua
local M = {}
function M:onStart()    end              -- once: at Play, or when it gets the script (a spawn)
function M:onUpdate(dt) end              -- every frame (dt in seconds)
function M:onPostPhysics(dt) end         -- after the physics step
function M:onCollisionEnter(other) end   -- other: an entity
function M:onCollisionExit(other)  end
function M:onDestroy()  end              -- script or entity removed, or the Play stops
return M
```

Every `.lua` in `scripts/autorun/` runs at Play on a headless entity named
`[autorun] <file>`.

## Names and conventions

- `engCreateEntity` is `eng.createEntity`; `ENG_ACCESS_READ` is `eng.ACCESS_READ`.
- **Entities are integers.** 0 means none (`eng.findEntity("X") == 0` when not found).
- **A failed call returns `nil, reason, code`.** `assert(eng.loadMesh(p))` raises with the reason.
  A wrong argument (a string for a number, NaN, infinity), or a path outside the project, raises.
- **Out parameters are returned**, in order: `local dx, dy = eng.readLookDelta()`.
- **Structs are tables**: vectors `{x=, y=, z=}`, quaternions `{x=, y=, z=, w=}`.
- **Components are tables**, by name or handle: `eng.getComponent(e, "core.Transform")`.
  `eng.setComponent` writes only the fields given.
- **What a callback adds, destroys or reparents is seen in the next callback**, as with a C system.
- **Each Play has a fresh Lua state.** No handle, query or global outlives its Play.

## A tour

```lua
local M = {}

function M:onStart()
    self.target = eng.findEntity("Target")
    self.boom = eng.createEntity("Boom")
    eng.addComponent(self.boom, "core.Transform", {position = {x = 0, y = 2, z = 0}})
    eng.log(eng.LOG_INFO, "Game", "started")
end

function M:onUpdate(dt)
    local t = eng.getComponent(self.entity, "core.Transform")
    eng.setComponent(self.entity, "core.Transform", {position = {x = t.position.x + dt, y = t.position.y, z = t.position.z}})

    local move = eng.getActionState("Move")            -- input.json's actions
    local jump = eng.getActionState("Jump")
    if jump and jump.pressed then eng.applyImpulse(self.entity, {x = 0, y = 5, z = 0}) end

    local hit = eng.raycast{origin = t.position, direction = {x = 0, y = -1, z = 0}, max_distance = 10}
    if hit.hit then eng.log(eng.LOG_INFO, "Game", "ground " .. hit.distance .. " below") end

    local time = eng.getTime()                         -- delta_seconds, elapsed_seconds, frame
end
return M
```

## By area

The one list of what each language can do: every C function is here, under
its Lua name or in the C only row (the generator gives each reason). It is
checked against the headers (`gen_lua_eng.py --check`, ctest `lua_eng_current`).

| Area | Calls |
|------|-------|
| Entities | `createEntity(name?)`, `destroyEntity`, `isEntityAlive`, `findEntity`, `getEntityName`, `setEntityName`, `setEntityParent(child, parent or 0)`, `getEntityParent`, `cloneEntity`, `getEntityStableId`, `findEntityByStableId` |
| Templates | `spawnPrefab("prefabs/Crate.cooked")` → the copy's root: a cooked .prefab, its entities with ids of their own |
| Components | `getComponent`, `setComponent`, `addComponent(e, c, values?)`, `removeComponent`, `hasComponent`, `findComponent`, `registerComponent{name=, fields=}` |
| Queries, changes | `createQuery{{"core.Camera"}, {"x", eng.ACCESS_WITH}}`, `queryEntities` (Lua only), `destroyQuery`, `subscribeChanges`, `readChanges`, `unsubscribeChanges` |
| Input (actions only) | `getActionState(action)` → `{held, pressed, released, x, y}`, `readLookDelta`, `getLookTotal`, `declareIntentAction`, `setLocalController`, `getIntent`, `setCursorCaptured`, `isCursorCaptured` |
| Physics | `raycast{origin, direction, max_distance}`, `getContacts`, `getEntityContacts`, `setVelocity`, `applyImpulse`, `teleport`, `moveCharacter(e, vx, vz)`, `jumpCharacter(e, speed)` |
| Random numbers | `randomFloat(stream?)` → 0 up to 1, `randomInteger(stream or nil, low, high)`, both ends included: from the simulation's seed, so a replay draws the same; name a stream per system. Lua's own generator is seeded from it too |
| Time, timers | `getTime()` → `{delta_seconds, elapsed_seconds, frame}`; `createTimer(seconds, repeat)`, `takeTimerFires(timer)` → fires since last asked, `getTimerRemaining`, `destroyTimer`: simulation time, paused with it; a one-shot ends once its fire is taken |
| Assets | `loadMesh`, `loadTexture`, `unloadMesh`, `unloadTexture`, `requestMesh`/`requestTexture` then `getLoadedMesh`/`getLoadedTexture` (0 while loading), `isAssetLoading`, `getAssetCounts`, `loadMaterial`, `createMaterial`, `unloadMaterial`, `getPrimitiveMesh` |
| Scenes | `loadScene`, `unloadScene`, `changeScene`, `preloadScene`, `isSceneReady`, `getSceneEntityCount`, `getLoadedSceneCount`, `getPlayStart` |
| Audio, animation | `playSound`, `playSoundAt(path, at)`, `stopSound`, `playAnimation(e, clip, fade)`, `setAnimationLooping`, `getAnimationDuration` |
| Navigation, debug | `navBuild`, `navFindPath`, `navProject`, `navReady`, `drawLine`, `drawSphere`, `drawBox` |
| Blobs | `createBlob(bytes)`, `getBlob`, `setBlob` |
| Window, engine | `getPrimaryWindow`, `setPrimaryWindow`, `getWindowInfo`, `getWindowCapabilities`, `setWindowTitle`, `setWindowMode`, `setWindowSize`, `setWindowSizeLimits`, `setWindowAspect`, `setWindowPosition`, `setWindowFlags`, `showWindow`, `focusWindow`, `getMonitors`, `getMonitorInfo`, `getMonitorModes`, `requestQuit`, `isRunning`, `setFrameCap`, `getWorkerCount`, `getUserDataDir`, `log(level, category, msg)`, `getLastErrorMessage`, `getApiVersion` |
| C only | The program's: `engCreateEngine`, `engDestroyEngine`, `engCreateWorld`, `engDestroyWorld`, `engGetWorldEngine`, `engCreateWindow`, `engDestroyWindow`, `engGetProjectWindowDesc`, `engRun`, `engStep`, `engStepWithDelta`, `engPumpEvents`, `engWaitEvents`, `engNextEvent`, `engSetSimulationPaused`, `engIsSimulationPaused`, `engGetProc`. Raw memory and threads: `engGetComponents`, `engGetEntityParents`, `engQueryBegin`, `engQueryNext`, `engQueryEnd`, `engMarkChanged`, `engCreateSystem`, `engDestroySystem`, `engParallelFor`, `engRunOnMain`, `engCheckComponentSize`, `engGetComponentSize`. UI (no Lua binding yet, WO-067): `engUiBeginFrame`, `engUiEndFrame`, `engUiPushNav`, `engUiNeedsFrame`, `engUiCreatePanel`, `engUiDestroyPanel`, `engUiBeginPanelFrame`, `engUiEndPanelFrame`, `engUiPanelNeedsFrame`, `engUiCreateImage`, `engUiDestroyImage` |

Asset, scene and template paths name the cooked file under the project's
cache (`"models/crate.cmesh"`, `"levels/one.scene"`, `"prefabs/Crate.cooked"`);
audio paths are the project's.

## From the old API

The hand-written tables were removed on 2026-12-05 with no compatibility layer.
A script that used them is rewritten:

| Old | `eng` |
|-----|-------|
| `self.entity:name()`, `isAlive()`, `destroy()` | `eng.getEntityName(e)`, `eng.isEntityAlive(e)`, `eng.destroyEntity(e)` |
| `e:getTransform()` / `e:setTransform(t)` | `eng.getComponent(e, "core.Transform")` / `eng.setComponent(e, "core.Transform", t)` |
| `e:get/set/add/has/remove(name, …)` | `eng.getComponent`, `setComponent`, `addComponent`, `hasComponent(e, eng.findComponent(name))`, `removeComponent(e, eng.findComponent(name))` |
| `e:setParent(p)` / `e:clearParent()` | `eng.setEntityParent(e, p)` / `eng.setEntityParent(e, 0)` |
| `e:applyImpulse(x,y,z)`, `e:setVelocity(x,y,z)` | `eng.applyImpulse(e, {x=,y=,z=})`, `eng.setVelocity(e, {x=,y=,z=})` |
| `e:move(vx,vz)`, `e:jump(s)`, `e:isGrounded()` | `eng.moveCharacter(e, vx, vz)`, `eng.jumpCharacter(e, s)`, `eng.getComponent(e, "core.CharacterState").grounded ~= 0` |
| `World.find(n)`, `World.create(n)` | `eng.findEntity(n)` (0, not nil, when absent), `eng.createEntity(n)` |
| `Input.keyDown/keyPressed/mouseDown` | an action in input.json: `eng.getActionState("Jump").held` / `.pressed` |
| `Input.axis(name)`, `Input.mouseDelta()` | `eng.getActionState("Move").x/.y`, `eng.readLookDelta()` |
| `Time.dt()`, `elapsed()`, `frame()` | `eng.getTime().delta_seconds`, `.elapsed_seconds`, `.frame` |
| `Log.info/warn/error(s)` | `eng.log(eng.LOG_INFO / LOG_WARN / LOG_ERROR, "Category", s)` |
| `Physics.raycast(ox,oy,oz, dx,dy,dz, d)` | `eng.raycast{origin={…}, direction={…}, max_distance=d}`; `entity` is an integer |
| `Audio.play(p)`, `playAt(p,x,y,z)` | `eng.playSound(p)`, `eng.playSoundAt(p, {x=,y=,z=})` |
| `Assets.loadMesh/loadTexture(p)` | `eng.loadMesh(p)` / `eng.loadTexture(p)`: nil, reason when absent, not 0 |
| `Assets.loadMeshAsync(p)` + `queryMesh(p)` | `eng.requestMesh(p)` + `eng.getLoadedMesh(p)` |
| `Assets.isLoading(p)`, `meshCount()`… | `eng.isAssetLoading(p)`, `eng.getAssetCounts().meshes` … |
| `Scene.load/unload/preload/isReady(p)` | `eng.loadScene`, `unloadScene`, `preloadScene`, `isSceneReady` |
| `Scene.entityCount(h)`, `activeCount()` | `eng.getSceneEntityCount(h)`, `eng.getLoadedSceneCount()` |
| `eng.entity(h)`, `eng.handle(e)` | not needed: an entity is an integer everywhere |

## Safety and sandboxing

- **Libraries**: only `base`, `table`, `string`, `math`, `coroutine`. No `io`, `os`, `package`,
  `debug`, `dofile`, `loadfile`, `load`, `require`, `collectgarbage`.
- **Files**: a script's module, and every path it gives `eng`, must be an ordinary file inside
  the project: absolute paths, `..`, `:`, and Windows device names (`NUL`, `COM1`…) raise, links
  must stay inside, and a device, a pipe or a folder is refused. Script files load as text, never
  as bytecode.
- **What scripts share is read-only**: `eng`, `math`, `string` and the other library tables
  cannot be changed, `rawset` included; the engine's globals (`print`, `pairs`, `eng`…) cannot be
  replaced; the strings' and the globals' metatables are locked. A script still makes globals of
  its own, and other scripts see them.
- **Time limit**: a call that runs longer than `scripting.timeLimitSeconds` (2 s by default) is
  stopped, with its script, even if the script catches the stop.
- **Weak tables**: weak values (`__mode = "v"`) work; weak keys alone are kept as strong keys.
  `__gc` finalizers are refused.
- **Errors**: a script that errors in a callback is flagged and not called again; the others run.
- **The engine's own entities** (components, systems, the flecs root) are refused to every call.
