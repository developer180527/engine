---
status: plan
id: WO-119
title: Every vendored library's allocations are proven to land on the engine's heap
program: process
priority: P2
size: S
state: todo
depends: []
touches:
  - src/core/memory/info.md
  - tests/nav_test.cpp
source: external review, 2026-12-04 (5.4); open-questions.md, Runtime
---
## Why
`src/core/memory/info.md` lists the hook each vendored library is routed through: Jolt, bgfx/bx, Lua, flecs, ozz, enkiTS, miniaudio, ImGui, Recast/Detour. Only Recast/Detour has a test that its allocations really land on the engine's heap (`nav_test`, BUG-0044). For the rest, a dependency bump that changes a hook's shape passes CI in silence, which is exactly how BUG-0044 survived.

## Done when
- [ ] One test per library: make one of its objects, and check that the expected `mem::Tag`'s allocation count moved and libc's did not. The cheap ones first (Lua, flecs, ozz, miniaudio, enkiTS), then Jolt and bgfx/bx headless.
- [ ] Each fails when its hook is unwired, tried once by hand and noted in its comment.
- [ ] `info.md`'s table names each test.

## Not in scope
GLFW's allocations: WO-103 removes GLFW.

## Log
