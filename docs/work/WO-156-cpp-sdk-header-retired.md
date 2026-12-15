---
status: plan
id: WO-156
title: The C++ SDK header retired — samples on the C API, tools on the engine's own headers
program: providers
priority: P2
size: M
state: todo
transition: true
depends: [WO-123]
touches:
  - include/engine/engine.h
  - samples/minimal_game/main.cpp
  - src/tools/engine_host.cpp
  - src/tools/scene_resave.cpp
source: DR-0046 (one boundary), 2026-12-11
---
## Why
`include/engine/engine.h` is a third boundary beside the C API and the kit ABI, and not a real one: it includes `runtime/runtime.h` and other private headers, so whatever links it reaches the engine's insides.

## Done when
- [x] `samples/minimal_game` and `sdk_sample_game(cpp)` written against `<eng/engine.h>` (or `eng.hpp`), or removed where another sample already shows the same thing
- [ ] `engine_host` and `scene_resave`, which are the engine's own tools, include the private headers they use directly
- [ ] `include/engine/engine.h` removed, no shim; `ARCHITECTURE.md` §4 lists one boundary

## Log
- 2026-12-15 the samples moved early, in WO-099 slice 13: both on `<eng/engine.h>`, linking `engine_capi`; API-01's baseline is engine_host and scene_resave.
