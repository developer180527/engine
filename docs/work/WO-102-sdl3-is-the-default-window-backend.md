---
status: plan
id: WO-102
title: SDL3 is the default window and input backend, proven on every CI leg first
program: providers
priority: P2
size: M
state: parked
parked-until: a real Windows and a real Linux machine are available for the raw-mouse measurement (input_ab accel), the one open item
depends: []
touches:
  - CMakeLists.txt
  - src/CMakeLists.txt
  - src/editor/CMakeLists.txt
  - src/runtime/platform/sdl3_platform.h
  - src/runtime/platform/sdl3_platform.cpp
  - src/runtime/platform/window_ops_sdl3.cpp
  - src/runtime/runtime_boot.cpp
  - src/tools/engine_host.cpp
  - modules/hid/src/hid_sdl3.cpp
  - .github/workflows/ci.yml
  - docs/process/open-questions.md
  - docs/process/porting.md
  - src/core/memory/mem.h
  - src/core/memory/mem.cpp
  - tests/sdl3_platform_memory_test.cpp
  - tests/empty_game_budget_test.cpp
  - tests/CMakeLists.txt
  - tests/platform_parity_test.cpp
  - src/editor/libgui/main.cpp
  - src/editor/libgui/libgui_editor.h
  - scripts/editor_smoke.py
  - modules/hid
  - .gitmodules
  - third_party/SDL
  - cmake/EngineRuntimeConfig.cmake
  - tests/raw_mouse_backend_test.cpp
  - src/tools/input_ab.cpp
  - src/tools/mouse_accel.h
  - tests/mouse_accel_test.cpp
source: owner, 2026-12-02 ("why are we still using ImGui and GLFW — switch properly to libgui and SDL3", SDL3 first)
---
## Why
SDL3 was chosen as the window and raw-input provider in August (root `CMakeLists.txt`: the draw is controller support: mapping database, hotplug, rumble, gyro). It has been "in progress" since. `ENGINE_WINDOW_BACKEND` still defaults to `glfw` ("default, complete"). No CI lane builds `sdl3`, so nothing stops it rotting. Two items wait on the switch:
- the allocator item in `open-questions.md`: neither backend's allocations reach the tagged heaps, and it is deferred "until SDL3 becomes the default";
- BUG-0009's missing artifact check: nothing stops GLFW creeping back into an SDL3 build.

No decision was ever recorded to keep GLFW. It is still the default because nobody finished the switch. This order finishes it. Deleting GLFW is WO-103, which comes after one clean stretch on the new default, so a regression found in that stretch is a revert of the default, not a re-port.

What SDL3 is and is not here does not change. Gameplay binds to actions through `InputManager` and never sees SDL (input directives). macOS mouse and keyboard stay on the native `hid_iohid` backend. On Windows and Linux there is no native mouse backend, so SDL3's relative mode is the gameplay mouse there, and that is the open question this order has to answer with a measurement, not an assumption.

## Done when
- [x] a CI lane builds `-DENGINE_WINDOW_BACKEND=sdl3` and runs the full suite on macOS, Linux and Windows (SDL3 from the package manager or vendored at `third_party/SDL`; the choice and its build-time cost recorded here)
- [x] **main-window control on SDL3**, the largest gap. `Sdl3Platform` implements none of it, so `windowControl()` is false and `monitors()` is empty. Missing: `windowControl`, `monitors`, `monitorById`, `monitorModes`, `canExclusiveFullscreen`, `canPositionWindow`, `setWindowMode`, `setWindowSize`, `setWindowPosition`, `setWindowSizeLimits`, `setWindowAspect`, `setWindowFlags`, `showWindow`, `focusWindow`, `windowState`, `takeWindowEvents`. `eng_window_test` and `device_heap_budget_test` then pass on SDL3 instead of skipping as if there were no display.
- [x] parity, checked item by item against `GlfwPlatform` and `window_ops_glfw.cpp`, each with a test or a recorded manual check: window create/resize/close, framebuffer vs window size and DPI, cursor modes, `waitEvents`, the live-resize hook, the native event hook, the hidden title bar, HDR output, UI input (`takeUiEvents`, clipboard, text input, IME rect, UI cursors), and tool windows (the editor's detached ImGui viewports)
- [x] the native window handle rows for SDL3 in `docs/process/porting.md` are done or carried forward to the Windows/Linux port by name
- [x] the editor runs on SDL3 (`imgui_impl_sdl3`, already wired in `src/editor/CMakeLists.txt`): open a project, Play, Stop, a detached Scene View, quit; the editor's screenshot compared with the GLFW build's
- [ ] gameplay mouse on Windows and Linux: SDL3 relative mode measured unaccelerated (raw `WM_INPUT` / XInput2 or the Wayland relative-pointer protocol) on the farm or a real machine, and its event-to-sample latency recorded against the macOS `hid_iohid` figure; if it is accelerated or slower, a native backend for that OS becomes a work order, not a hidden default
- [x] `SDL_SetMemoryFunctions` routes SDL's allocations through `engine_core` under a tag; the `open-questions.md` allocator item closes for SDL3 (GLFW's half dies with WO-103)
- [x] BUG-0009's proof becomes a test: an SDL3 build's `engine_player` and `editor` contain no GLFW symbol (`nm`, as the `shipping-runtime` lane asserts Assimp is absent)
- [x] the idle-cost check holds on SDL3: `empty_game_budget_test` and `device_heap_budget_test` pass with no new allowance
- [x] then the default flips to `sdl3`; `glfw` stays selectable and its CI lane stays green until WO-103

## Contract
Nothing in a contract. A host that sets nothing gets SDL3 windows. `ENGINE_WINDOW_BACKEND=glfw` still works until WO-103. The installed SDK gains a dependency on SDL3, which the CMake package config has to find; that is part of the CI lane.

## Log
- 2026-12-15 WO-103 removed GLFW, early (its reasons are there). The open item above needs no GLFW: it measures SDL3's relative mode against the macOS `hid_iohid` figure. BUG-0009's symbol test (`no_glfw_in_sdl3_build`, `scripts/check_no_glfw.py`) went with GLFW, since there is no GLFW left to link; the audit rule PLAT-01 keeps the name out of the tree instead.
