## BUG-0109 — the SDL3 editor took ImGui's window IDs for windows: no Scene View camera, and a crash on tearing off a panel
- found:     2026-12-02
- status:    fixed
- class:     logic
- where:     src/editor/imgui/imgui_bgfx.cpp, src/editor/editor_app.h, src/editor/panels/game_view_panel.h
- symptom:   on an SDL3 build of the editor, the Scene View's fly camera (right mouse, WASD) did nothing, and Play's cursor capture and Esc did nothing in the Game View. Tearing any panel off into its own OS window aborted the editor. The GLFW build was fine. Found by the new `editor --smoke` (WO-102): "the Scene View is drawn, in the main window" failed, then the detach step aborted (exit 134).
- cause:     the editor read `ImGuiViewport::PlatformHandle` as a window-ops handle (`wsi::WindowHandle`) in four places: the Scene View's and Game View's host window, and the bgfx swap-chain callbacks for a detached viewport. ImGui's GLFW backend stores the `GLFWwindow*` there, which is what window ops take. Its SDL3 backend stores the SDL window ID (1, 2, ...). SDL validates window pointers, so `wsi::isFocused((void*)1)` returned false and every camera and capture check quietly said "not focused". A detached viewport's swap chain was created from a native handle looked up on that ID, which aborted.
- fix:       `imguiViewportWindow(vp)` in `imgui_bgfx.cpp`, the one file that names the ImGui platform backend, maps a viewport to its window-ops handle: `SDL_GetWindowFromID` on SDL3, the stored pointer on GLFW. All four sites use it.
- pinned-by: scripts/editor_smoke.py, src/editor/main.cpp
- lane:      gui
- proof:     `editor_smoke` (ctest label `gui`, needs a display and a GPU, so not CI): before, on SDL3, 1 check failed and the editor aborted at the detach; after, 9 of 9 on SDL3 and on GLFW.

**Why nothing caught it.** No test drove the editor at all, and no CI lane built the
editor on SDL3 until 772382d. The smoke test needs a display and a GPU, which CI
runners do not reliably have, so it runs locally under `ctest -L gui`; WO-102
requires it on both builds before the default flips.
