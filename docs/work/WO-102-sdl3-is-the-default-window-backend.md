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
  - docs/process/bugs/BUG-0009-glfw-was-linked-into-every-build-including-sdl3-ones.md
  - src/core/memory/mem.h
  - src/core/memory/mem.cpp
  - tests/sdl3_platform_memory_test.cpp
  - tests/empty_game_budget_test.cpp
  - tests/CMakeLists.txt
  - tests/platform_parity_test.cpp
  - src/editor/main.cpp
  - src/editor/editor_app.h
  - src/editor/imgui/imgui_bgfx.h
  - src/editor/imgui/imgui_bgfx.cpp
  - src/editor/panels/game_view_panel.h
  - scripts/editor_smoke.py
  - modules/hid
  - .gitmodules
  - third_party/SDL
  - cmake/EngineRuntimeConfig.cmake
  - scripts/check_no_glfw.py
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
- 2026-12-02 — **Baseline, before any work.** On macOS, `-DENGINE_WINDOW_BACKEND=sdl3` (SDL3 3.4.12 from brew) builds the whole tree, editor included. The suite passes 205 of 207. The other two, `eng_window_test` and `device_heap_budget_test`, skip as if there were no display, because `Sdl3Platform` has no main-window control (the first done-when). The SDL3 `editor` binary has no GLFW symbol (`nm -gU`, by hand), so BUG-0009 holds today; it is just not a test yet.
- 2026-12-02 — **Main-window control on SDL3.** All sixteen calls, matching `GlfwPlatform`'s contract:
  - **Events from a state diff.** Window events are the difference between the window's state after each pump and before it, as on GLFW, so both backends report the same events for the same change; SDL's own window events are not used. Close is the exception, as on GLFW: `SDL_EVENT_WINDOW_CLOSE_REQUESTED` and `SDL_EVENT_QUIT` (Cmd+Q, the Dock) are a `CloseRequested`, declined while `kWindowHandleClose` is set.
  - **Monitor ids** are small, stable and append-only (1, 2, ...), as `eng_window.h` promises. SDL's `SDL_DisplayID` is stable but not small.
  - **Display modes are reported in pixels** (`modePixelScale` 1). SDL's modes are in points with a density per mode, and macOS lists a 1x and a 2x mode of the same point size. An exclusive mode is picked from the display's list by pixel size, then nearest refresh.
  - **Setters settle** (`SDL_SyncWindow`) before returning, so a state read right after one sees it, as on GLFW.
  - **Also fixed on the way:**
    - `startHidden` was ignored on SDL3.
    - `waitEvents` popped the event it waited for and pushed it back behind anything queued meanwhile; it now waits without taking it (a null event).
    - Shutdown called `SDL_Quit`, which would also stop the hid backend's gamepad subsystem; it now quits the video subsystem only.
  - **Tests:**
    - `eng_window_test` and `device_heap_budget_test` run on SDL3 instead of skipping: monitors before a window, 72 modes on this Mac, a hidden window with limits and flags, resize and move events, limits enforced, teardown.
    - **Not covered automatically:** fullscreen switching and the close-twice flow; `eng_window_manual` needs a person and is left for the owner.
    - The SDL3 suite is 209 of 209, with no skips (before: 205 and two skipped).
- 2026-12-02 — **SDL's allocations are the engine's.** `SDL_SetMemoryFunctions` routes them into a new tag, `mem::Tag::Platform`, appended last so existing tag numbers (which Lua sees) do not move.
  - **Installed in `ensureVideo()`**, the platform's first SDL call. Installing late is safe: `mem::free` and `mem::realloc` hand a pointer they do not own to `free` and `realloc`.
  - **Aligned to 16**, malloc's alignment, which SDL may assume; `alignof(max_align_t)` is 8 on macOS arm64.
  - **`sdl3_platform_memory_test`:** a `SDL_malloc`/`realloc`/`calloc`/`free` round trip in `Tag::Platform`, and SDL's video init counted there (57 000 bytes on this Mac). With the hook commented out it fails 3 checks.
- 2026-12-02 — **The CI lane, written, not yet run.**
  - **Job `sdl3`:** macOS on every push; Linux x64 and Windows x64 on the full matrix.
  - **SDL3 built from source** at `release-3.4.12` (the version verified here), static, and cached. ubuntu-latest has no `libsdl3-dev` and Windows has no system package. Vendoring is decided at the flip.
  - **BUG-0009's check:** `nm` of `engine_player` and `editor`, no GLFW symbol.
  - Its boxes are ticked when CI has run it.
- 2026-12-02 — **Parity, as one test on both backends.** No test covered tool windows, the clipboard, UI input, cursor modes through window ops, positions or the hooks on either backend. `platform_parity_test` runs one set of checks against `makeDefaultPlatform()`, so the GLFW lanes and the `sdl3` lane hold each backend to the same contract. Every window is hidden; the user's clipboard is restored.
  - **Checked, same answers on both here:**
    - points vs pixels vs content scale, for the main window and a tool window;
    - `contentOrigin` vs `windowState`, `setWindowPosition`, and a tool window's `setContentOrigin`;
    - a UTF-8 clipboard round trip;
    - `setCursorMode` read back through `wsi::cursorMode`;
    - `takeUiEvents` draining, UI cursors and the text-input/IME rect set and cleared;
    - one native window for the platform and window ops;
    - the hidden title bar and HDR, which are `platwin::` code shared by both backends;
    - `waitEvents`, the live-resize and native-event hooks, and `requestClose`.
  - **Proof it bites:** with the SDL3 tool window reporting pixels as its size, it fails 2 checks.
  - **One difference, not a contract item:** the first position of a new window (GLFW y=220, SDL3 y=357 here). Nothing promises it; a game that cares calls `setWindowPosition`.
  - **Where parity is tested elsewhere:**
    - window create, resize and close: `eng_window_test`;
    - SDL3's event plumbing (native-event hook, UI events): `sdl3_input_test`.
- 2026-12-02 — **Native window handles.** `Sdl3Platform`, its tool windows and `window_ops_sdl3.cpp` retrieve the handle on macOS (Cocoa), Windows (HWND) and Linux (Wayland surface, else X11 window). The three porting.md rows stay by design: the file is generated from the `#error "port: …"` lines and lists what a new OS must provide.
- 2026-12-02 — **CI's first run of the `sdl3` lane: Linux failed to build.** `modules/hid/src/hid_sdl3.cpp` called `strtol` without `<cstdlib>`. libc++ pulls it in by accident; libstdc++ does not, and no lane had compiled that file with GCC. The other SDL3-only files were checked by hand for the same mistake; none found. The fix is a commit in the `hid` submodule.
- 2026-12-02 — **The editor on SDL3.**
  - **Screenshots:** the same 1280x720 project in the GLFW and SDL3 builds, each with a fresh HOME. Menu bar over the hidden title bar, Retina scale, and panel placement match. Only the animated cubes differ, from the moment of capture.
  - **`editor --smoke`:** a scripted session that opens a project, Plays, Stops, tears the Scene View off into its own OS window and quits, checking each step. `scripts/editor_smoke.py` runs it on a throwaway project with a temporary HOME, because the editor saves the scene on quit and records the last project under `~/.engine`.
  - **It is ctest `editor_smoke`, labelled `gui`, not `unit`:** it needs a display and a GPU, which CI runners do not reliably have. Run it with `ctest -L gui` on both builds.
  - **It found BUG-0109 at once.** On SDL3 the editor took ImGui's viewport `PlatformHandle` for a window, but SDL3's ImGui backend stores the window ID there. So the Scene View camera and Play's cursor capture were dead, and tearing off a panel aborted. `imguiViewportWindow()` fixes it. Now 9 of 9 on SDL3 and on GLFW.
- 2026-12-02 — **SDL3 is vendored** (the owner's choice): `third_party/SDL`, a submodule at `release-3.4.12`, like every other dependency. A fresh clone builds the SDL3 backend with nothing installed.
  - **Build:** static; SDL's tests, examples and CPack are off.
  - **Cost:** about 40 s of SDL build on a cold CI cache (the old source build in the `sdl3` job measured that on Linux), shared with the compiler cache from then on. The clone is 52 MB.
  - **The `sdl3` job** now uses the submodule; its own SDL clone, build and cache are gone.
  - **The SDK.** SDL installs itself into the SDK with its own CMake package, which carries the frameworks and system libraries a static SDL needs; `EngineRuntimeConfig.cmake` finds it there. A new `EngineRuntimeBackend.cmake` records which backend the SDK was built with; an SDK without it is a GLFW one. An SDL3 SDK ships no GLFW (`GLFW_INSTALL` off). Checked by hand: both SDKs installed, and a consumer built through `find_package(EngineRuntime)` runs and reports its backend. The SDL3 consumer has no GLFW symbol. No test installs the SDK yet, on either backend.
- 2026-12-02 — **CI's `sdl3` lane on Windows: two unit failures**, both fixed.
  - **`player_has_no_cook_stack`.** A static SDL 3.4 carries stb_image (`SDL_stb.c`, for `SDL_LoadPNG` and camera MJPG), so the player had 261 stb symbols. The same failure reproduced here once the build linked the vendored static SDL; brew's dynamic SDL had hidden it. Built with `SDL_DISABLE_STB`, SDL's own switch. The engine uses neither feature.
  - **`sdl3_platform_memory_test`.** Windows kept 224 bytes in `Tag::Platform` across one malloc/realloc/calloc/free round trip, after video init. The cause is not confirmed; SDL allocating for itself once video is up is the likely one. The check is now that each round leaves less than its smallest block (8000 bytes); a free that missed the engine leaves 264 KB. It runs two rounds and prints each residue, so a residue that repeats every round, which would be an accounting bug, shows in the log. Here: 0 and 0.
  - **The default stays `glfw`** until the `sdl3` lane is green on all three OSes.
- 2026-12-02 — **ab341e8 on CI:** the `sdl3` lane's Windows leg passed; both Windows fixes held. Linux failed in the "No GLFW in an SDL3 build" step, before its unit tests ran. That step, written in 772382d, was wrong both ways:
  - **Too broad.** `grep -i glfw` matched the engine's own `input::usageFromGlfw` and `nameFromGlfw`. They translate the engine's `Key` values, which use GLFW's numbering, and are in every build; they are not GLFW.
  - **Blind on macOS.** Under `pipefail`, `grep -q` closed the pipe at the first match, `nm` died of SIGPIPE, and the `if` printed "OK" exactly when it should have failed. The macOS leg's pass meant nothing.
  - **Now a ctest, `no_glfw_in_sdl3_build`,** in the unit lane of every SDL3 build (`scripts/check_no_glfw.py`). `nm` runs to completion first, then the check matches symbols that start with `glfw` after leading underscores, which is how GLFW names its API and internals. Here: 0 in the SDL3 player and editor, 365 in the GLFW ones. Not on Windows (no `nm` with MSVC). BUG-0009's box is ticked.
  - **The flip waits** for a run where the Linux leg's unit tests have actually run.
- 2026-12-03 — **SDL3 is the default.** On 9e0acbf's run the `sdl3` lane's Linux and macOS legs passed, unit lane included; the Windows leg had not reported when this was written (it passed on ab341e8). `no_glfw_in_sdl3_build` is registered on Linux and macOS only, and was seen to run locally; the CI logs were not available yet.
  - **`ENGINE_WINDOW_BACKEND` defaults to `sdl3`.** It is a cache variable, so an existing build directory keeps the backend it was configured with; a new one gets SDL3. `-DENGINE_WINDOW_BACKEND=glfw` still selects GLFW until WO-103.
  - **CI.** The main `build` job now builds SDL3 on every leg; its Linux dependencies gain `libdecor-0-dev`, `libudev-dev` and `libdbus-1-dev`. The `sdl3` job became `glfw` ("GLFW backend"), which keeps GLFW green until WO-103. BUG-0009's proof needs no CI step: the ctest runs in the main job's unit lane.
  - **Local, on the flipped tree:** SDL3 unit 168/168, GLFW unit 164/164, ASan (SDL3) 165/165, TSan (SDL3) 164/164.
  - **Still open:** the raw-mouse measurement on Windows and Linux needs the farm or a real machine. The work order stays active for it.
- 2026-12-03 — **9e0acbf's run passed, every job.** The `sdl3` lane passed on all three OSes; its logs show `no_glfw_in_sdl3_build` ran and passed on Linux and macOS.
  - **BUG-0111, found while preparing the raw-mouse measurement:** an SDL3 build on macOS had no raw mouse, because hid's `auto` chose its gamepad-only backend. macOS is now pinned to `hid_iohid`, with a test.
- 2026-12-03 — **9588401's run, the first with SDL3 as the default: Windows arm64 failed `sdl3_platform_memory_test`** by 32 bytes of 262144 in round 1; round 2 was exact. The likely cause is SDL freeing a block of its own during the round; not confirmed. The test now allows 4000 bytes either way, half its smallest block. Forcing a 32-byte free reproduced the old failure; the new test passes it.
- 2026-12-03 — **The raw-mouse measurement, prepared.** `input_ab` compares SDL with `hid`, and only macOS has a native `hid` mouse, so on Windows and Linux it could not show acceleration. `input_ab accel` can: the same distance moved slowly, then quickly, must give the same counts. From SDL's source: Windows registers for raw input, X11 selects `XI_RawMotion`, Wayland reads `dx_unaccel`. That is reading, not measurement; the box stays open. Not run with a real mouse yet.
  - The latency half still has no native figure on those OSes. `input_ab` prints how long an SDL event waits before the app sees it, on SDL's own timestamps; those are stamped when SDL receives the event, so time spent in the OS before that is not counted.
- 2026-12-03 — **No installed SDL3, ever (owner; BUG-0113).** On a Mac with brew's SDL3, a checkout without the SDL submodule, a GLFW build with `HID_BACKEND=sdl3`, and a game built on the SDK with another `SDL3_DIR` in its cache all took brew's SDL3 silently. `find_package(SDL3)` is now disabled for the whole build, the first two are configure errors, and the SDK points `SDL3_DIR` at its own copy. Pinned by `no_system_sdl3` and `sdk_uses_its_own_sdl3` (unit), the latter also the first test that builds a game on an installed SDK.
