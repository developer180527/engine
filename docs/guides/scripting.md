---
status: unreviewed
---
# Scripting

One API for every language: the C API, `include/eng/engine.h` (DR-0028).
Each language is a binding of it.

| Language | Status | How |
|----------|--------|-----|
| **C / C++** | shipping | `#include <eng/engine.h>`: a program, or a module the engine loads |
| **Lua 5.4** | shipping | `LuaScriptPlugin`; the API is the global `eng`, generated from the headers |
| **C#** | planned | the same C API |

The engine's kit ABI (`include/engine/engine_api.h`) is what C kits built
against the engine's table use; scripts never see it.

## Lua

Attach `LuaScriptPlugin`, and have the host call `engInternalHostLua(rt)`
before `attachPlugins()` (`capi/eng_internal.h`; without it the plugin logs
that scripts have no `eng`). Then put a `ScriptComponent` (a project-relative
script path) on an entity, or drop `.lua` files into `assets/scripts/autorun/`
(one headless entity per file).

A script returns a table of methods. State lives on `self`; `self.entity` is
its entity, an integer:

```lua
local M = {}

function M:onStart()
    self.speed = 2.0
    eng.log(eng.LOG_INFO, "Game", "hello from " .. eng.getEntityName(self.entity))
end

function M:onUpdate(dt)
    local t = eng.getComponent(self.entity, "core.Transform")
    t.position.y = t.position.y + self.speed * dt
    eng.setComponent(self.entity, "core.Transform", {position = t.position})
end

function M:onCollisionEnter(other) end
function M:onCollisionExit(other)  end
function M:onDestroy() end

return M
```

**Live reload:** editing any loaded `.lua` while the simulation runs rebuilds
all script instances from fresh source within ~1 second (`onDestroy` →
`onStart`; script-local state resets, entities and the world are untouched).

**Each Play has a fresh Lua state**, so nothing a script made outlives it.

**Sandbox:** only base/table/string/math/coroutine are open. No `io`, `os`,
`require`, `load`, or file access; script paths are confined to the project.

The calls, by area, and the table from the old `World`/`Input`/`self.entity:`
API: [scripting-api.md](scripting-api.md).
