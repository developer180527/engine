---
status: plan
id: WO-123
title: C kits on eng; the kit ABI table retired
program: providers
priority: P2
size: L
state: todo
depends: [WO-099, WO-135]
contracts: [kit-abi]
touches:
  - include/engine/engine_api.h
  - include/engine/engine_api_table.h
  - src/runtime/scripting/engine_api.cpp
source: retiring the Lua bindings, 2026-12-05: the kit ABI is the last second surface
transition: true
---
## Why
Lua now reaches the engine only through `eng`, but C kits still use `engine_api.h` and its frozen table (`engineTeleport`, `engineKeyDown`, ...), a second public surface with its own names and rules, which keeps old `ScriptHost` methods alive.

## Done when
- [ ] every in-repo kit and sample written against `<eng/engine.h>`, through `engGetProc`/`eng_client.h` where it is a shared library
- [ ] `engine_api*.h`, `engine_api.cpp` and the `ScriptHost` methods only they used are removed; no shim (the gitignored kits are rewritten by the owner)
- [ ] the kit-abi contract retired, and its tests moved to the C API's

## Contract
Nothing: nothing changes for a game until a kit moves: both surfaces work side by side, and kit-abi stays frozen until the last in-repo kit is off it.
