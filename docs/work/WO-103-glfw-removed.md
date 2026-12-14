---
status: plan
id: WO-103
title: GLFW removed — one window backend
program: providers
priority: P2
size: S
state: done
done: 2026-12-15
evidence: local macOS build on SDL3 and the full suite; audit rule PLAT-01 shown failing on a planted name; CI's Linux, Windows and sanitizer legs on the next push
depends: []
touches:
  - CMakeLists.txt
  - src/CMakeLists.txt
  - src/editor/CMakeLists.txt
  - src/runtime/platform/glfw_platform.h
  - src/runtime/platform/glfw_platform.cpp
  - src/runtime/platform/window_ops_glfw.cpp
  - src/runtime/runtime_boot.cpp
  - src/runtime/input/input_system.h
  - third_party/glfw
  - .gitmodules
  - .github/workflows/ci.yml
source: owner, 2026-12-02; follows WO-102
---
## Why
After WO-102, GLFW is a second backend that every platform change must be written for twice, that CI must build twice, and whose allocations never reach the tagged heaps. Once SDL3 has been the default through a clean stretch, keeping GLFW only buys a rollback that is no longer needed.

## Done when
- [x] SDL3 has been the default for at least two weeks of commits with no backend regression open, or the reason to delete earlier is written here
- [x] `glfw_platform.*`, `window_ops_glfw.cpp` (`imgui_impl_glfw.cpp` went with the ImGui editor, WO-106), the `third_party/glfw` submodule and the `glfw` CI lane are gone
- [x] `ENGINE_WINDOW_BACKEND` is removed, or it keeps only `sdl3` plus `none` for embedders that supply their own window, with the choice recorded
- [x] no file under `src/` or `modules/` names GLFW, and an architecture-audit rule keeps it that way
- [x] the `open-questions.md` allocator item is closed (GLFW's half is gone)

## Contract
Nothing: the backend was never part of a contract. A host that passed `-DENGINE_WINDOW_BACKEND=glfw` gets a configure error naming this order.

## Log
- 2026-12-15 Done early, at the owner's word ("remove GLFW now, do WO-103"), 12 days into SDL3 as the default rather than 14. Why earlier is safe:
  - every CI leg (macOS, Linux, Windows x64 and arm64, the sanitizers) has built and passed on SDL3 since WO-102; the GLFW lane caught nothing those did not (CI run 49376497823: its one failure was the same `runaway_log` timeout as the SDL3 Windows legs);
  - WO-102's one open item does not need GLFW: it measures SDL3's relative mouse against the macOS `hid_iohid` figure, so the dependency on WO-102 was dropped;
  - the lane cost two CI jobs a push (three on schedule), and every platform change was written twice.
- `ENGINE_WINDOW_BACKEND` is removed, with no `none`: a server build (`ENGINE_SERVER_BUILD`) is the no-window case, and an embedder that supplies its own window passes its `IPlatform` to `init()`, which needs no build option. Asking for any other backend is a configure error naming this order, and tells a build directory configured before it to run `cmake -U ENGINE_WINDOW_BACKEND -B <dir>`.
- Found on the way: this machine's `build/` was still a GLFW build (configured before WO-102 made SDL3 the default), so local runs had not exercised SDL3 until this change; only CI had.
- Gone: the GLFW platform and window seam, `title_bar_stub.cpp` (built only for GLFW on Linux), the submodule, the CI lane, `scripts/check_no_glfw.py` and its test `no_glfw_in_sdl3_build` (BUG-0009's proof; nothing is left to link). The input helpers named for GLFW were renamed for the engine's own key codes (`usageFromKey`, `nameFromKey`). PLAT-01 in `scripts/engine_audit.py` fails on any file under `src/`, `include/`, `modules/`, `samples/` or `cmake/` that names GLFW, comments included, and is not baselinable.
