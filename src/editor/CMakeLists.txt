# ── editor — the editor application, on libgui (WO-105, WO-106) ─────────────
# One front end: libgui, drawn through the renderer's libgui drawer
# (engine_libgui_bgfx); no other UI library, no window library named.
# Everything engine-side comes from engine_runtime; the UI-free half every
# front end would share is editor_core (src/editor/core).
#
# The window-ops seam ships in engine_runtime as runtime/platform/window_ops.h:
# multi-window support is what any host driving more than one window needs.
#
# libgui needs what game UI needs (root CMakeLists.txt: Rust, and not a TSan
# build on Apple, which cannot link libgui beside Objective-C). Without it
# there is no editor in the build, and it says so.
if(NOT ENGINE_GAME_UI)
    message(STATUS "editor: not built, as libgui cannot link in this build (game UI is OFF)")
    return()
endif()

# Kept at build/editor (not build/src/editor/...). ENABLE_EXPORTS: project
# kits dlopened at Play resolve engine symbols (flecs, the C API, logger) from
# this executable, as from engine_host.
add_executable(editor
    libgui/main.cpp
    libgui/ui_draw.cpp)
target_include_directories(editor PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
# engine_libgui_bgfx (and libgui) come with engine_runtime, which links them
# for game UI: naming them again makes Apple's linker warn.
target_link_libraries(editor PRIVATE
    engine_capi            # engine_runtime, and the C API a project's C kits run on at Play (WO-094)
    engine_cooking         # the CookService: the editor is the cook provider (WO-017, WO-018)
    editor_core)
set_target_properties(editor PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}
    ENABLE_EXPORTS ON)
