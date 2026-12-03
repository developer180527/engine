## BUG-0113 — the engine took an installed SDL3 without a word: a checkout without the submodule, hid on SDL3 in a GLFW build, and the SDK's consumers
- found:     2026-12-03
- status:    fixed
- class:     build
- where:     CMakeLists.txt, cmake/EngineRuntimeConfig.cmake
- symptom:   on a Mac with brew's SDL3, three configurations built against it instead of `third_party/SDL`, with no warning: (1) an SDL3 build of a checkout whose SDL submodule is not checked out (`SDL3_DIR=/opt/homebrew/lib/cmake/SDL3`, links `/opt/homebrew/lib/libSDL3.0.dylib`); (2) a GLFW build with `HID_BACKEND=sdl3` (hid's own `find_package(SDL3)`); (3) a game built on an installed SDL3 SDK whose cache already named another SDL3: the SDK's config read that package, not its own. The engine must never use an installed SDL3 (owner, 2026-12-03).
- cause:     (1) the top-level CMakeLists fell back to `find_package(SDL3)` when the submodule was missing; (2) hid finds SDL3 itself when no `SDL3::SDL3` target exists; (3) the SDK config's `find_dependency(SDL3 PATHS <sdk> NO_DEFAULT_PATH)` still tries `SDL3_DIR` first.
- fix:       `CMAKE_DISABLE_FIND_PACKAGE_SDL3` for the whole build; a missing submodule is a configure error naming `git submodule update --init third_party/SDL`; `HID_BACKEND=sdl3` without the SDL3 window backend is a configure error; the SDK config points `SDL3_DIR` at its own copy before finding it.
- pinned-by: scripts/check_no_system_sdl.py, scripts/check_sdk_sdl3.py, tests/CMakeLists.txt
- lane:      unit
- proof:     `check_no_system_sdl.py` on (1) and (2) as configured before the fix: FAIL, 8 brew SDL3 files each, `libSDL3.0.dylib` among them. After, both configurations stop at configure with the errors above, and the real builds pass. `sdk_uses_its_own_sdl3` with the config before the fix: FAIL, "the SDK's config read the SDL3 package SDL3_DIR named"; after: the game configures, links, and names no outside SDL3.

**Why nothing caught it.** CI runners have no SDL3 installed, so every fallback
failed there loudly; only a developer machine with brew's SDL3 took it quietly.
Nothing installed the SDK and built a game on it at all.
