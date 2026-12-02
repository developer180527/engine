---
status: plan
id: WO-103
title: GLFW removed — one window backend
program: providers
priority: P2
size: S
state: todo
depends: [WO-102]
touches:
  - CMakeLists.txt
  - src/CMakeLists.txt
  - src/editor/CMakeLists.txt
  - src/runtime/platform/glfw_platform.h
  - src/runtime/platform/glfw_platform.cpp
  - src/runtime/platform/window_ops_glfw.cpp
  - src/runtime/runtime_boot.cpp
  - src/runtime/input/input_system.h
  - src/editor/imgui/imgui_impl_glfw.cpp
  - third_party/glfw
  - .gitmodules
  - .github/workflows/ci.yml
source: owner, 2026-12-02; follows WO-102
---
## Why
After WO-102, GLFW is a second backend that every platform change must be written for twice, that CI must build twice, and whose allocations never reach the tagged heaps. Once SDL3 has been the default through a clean stretch, keeping GLFW only buys a rollback that is no longer needed.

## Done when
- [ ] SDL3 has been the default for at least two weeks of commits with no backend regression open, or the reason to delete earlier is written here
- [ ] `glfw_platform.*`, `window_ops_glfw.cpp`, `imgui_impl_glfw.cpp` (if the ImGui editor still exists then; WO-106 may have deleted it first), the `third_party/glfw` submodule and the `glfw` CI lane are gone
- [ ] `ENGINE_WINDOW_BACKEND` is removed, or it keeps only `sdl3` plus `none` for embedders that supply their own window, with the choice recorded
- [ ] no file under `src/` or `modules/` names GLFW, and an architecture-audit rule keeps it that way
- [ ] the `open-questions.md` allocator item is closed (GLFW's half is gone)

## Contract
Nothing: the backend was never part of a contract. A host that passed `-DENGINE_WINDOW_BACKEND=glfw` gets a configure error naming this order.
