# ── editor — the editor application, on ImGui or libgui (WO-105) ─────────────
# ENGINE_EDITOR_UI names which front end is `editor`; the other is built as
# editor_imgui or editor_libgui. The ImGui one is the only target that links
# ImGui. Everything engine-side comes from
# engine_runtime; this layer adds panels, gizmos, docking, and the ImGui
# platform/renderer glue (GLFW + bgfx backends).
#
# The window-ops seam used to live here (window_ops_glfw.cpp /
# window_ops_sdl3.cpp) and now ships in engine_runtime as
# runtime/platform/window_ops.h — multi-window support was never an editor
# feature, it is what any host driving more than one window needs, and keeping
# it here forced a Qt or Rust editor to reinvent it against GLFW directly.
#
# What remains backend-specific to the EDITOR is exactly one thing: the ImGui
# platform backend.
if(ENGINE_WINDOW_BACKEND STREQUAL "sdl3")
    # Upstream ImGui backend, used straight from third_party rather than
    # vendored into the editor: there is nothing local to patch in it.
    set(EDITOR_WINDOW_SOURCES
        ${CMAKE_SOURCE_DIR}/third_party/imgui/backends/imgui_impl_sdl3.cpp)
else()
    set(EDITOR_WINDOW_SOURCES imgui/imgui_impl_glfw.cpp)
endif()

# The ImGui renderer's two shaders, compiled by this build's shaderc from bgfx's
# own sources, like the engine's shaders (build/shaders/<profile>/). They used
# to be checked-in binaries (vs_/fs_ocornut_imgui.bin.h, shader format v11):
# bgfx 1.172 refuses anything below v12, so after the WO-101 stage 5 update the
# editor's UI program failed to create on every platform. Built, they can't go
# stale with bgfx again. A target of their own, so the test that pins them
# (editor_imgui_shaders_test) can depend on them without the editor.
#
# The fragment shader is the editor's own copy (imgui/shaders/), because bgfx's
# fails --Werror under DXBC on Windows; see the note in its imgui_output.sh.
# The vertex shader and varyings are bgfx's, unchanged.
set(EDITOR_IMGUI_SHADER_DIR ${CMAKE_SOURCE_DIR}/third_party/bgfx/examples/common/imgui)
set(EDITOR_IMGUI_FS_DIR     ${CMAKE_CURRENT_SOURCE_DIR}/imgui/shaders)
bgfx_compile_shaders(
    TYPE VERTEX
    SHADERS ${EDITOR_IMGUI_SHADER_DIR}/vs_ocornut_imgui.sc
    VARYING_DEF ${EDITOR_IMGUI_SHADER_DIR}/varying.def.sc
    OUTPUT_DIR ${SHADER_OUTPUT_DIR}
    INCLUDE_DIRS ${BGFX_SHADER_INCLUDES}
    AS_HEADERS
    OUT_FILES_VAR _imgui_vs_outputs
)
bgfx_compile_shaders(
    TYPE FRAGMENT
    SHADERS ${EDITOR_IMGUI_FS_DIR}/fs_ocornut_imgui.sc
    VARYING_DEF ${EDITOR_IMGUI_SHADER_DIR}/varying.def.sc
    OUTPUT_DIR ${SHADER_OUTPUT_DIR}
    INCLUDE_DIRS ${BGFX_SHADER_INCLUDES} ${CMAKE_SOURCE_DIR}/third_party/bgfx/examples/common
    DEPENDS ${EDITOR_IMGUI_FS_DIR}/imgui_output.sh
    AS_HEADERS
    OUT_FILES_VAR _imgui_fs_outputs
)
add_custom_target(editor_imgui_shaders
    DEPENDS ${_imgui_vs_outputs} ${_imgui_fs_outputs}
    SOURCES ${EDITOR_IMGUI_SHADER_DIR}/vs_ocornut_imgui.sc
            ${EDITOR_IMGUI_FS_DIR}/fs_ocornut_imgui.sc
            ${EDITOR_IMGUI_SHADER_DIR}/varying.def.sc)

if(NOT ENGINE_EDITOR_UI MATCHES "^(imgui|libgui)?$")
    message(FATAL_ERROR "ENGINE_EDITOR_UI is '${ENGINE_EDITOR_UI}': libgui, imgui, or empty")
endif()
# The libgui editor needs what game UI needs (root CMakeLists.txt: Rust, and
# not a TSan build on Apple, which cannot link libgui beside Objective-C).
if(ENGINE_GAME_UI)
    set(_editor_libgui ON)
elseif(ENGINE_EDITOR_UI STREQUAL "libgui")
    message(FATAL_ERROR "ENGINE_EDITOR_UI=libgui, but this build cannot link libgui (game UI is OFF; see above)")
else()
    set(_editor_libgui OFF)
endif()
# Empty: libgui is the editor (WO-105), where it builds.
set(_editor_ui "${ENGINE_EDITOR_UI}")
if(_editor_ui STREQUAL "")
    if(_editor_libgui)
        set(_editor_ui libgui)
    else()
        set(_editor_ui imgui)
        message(STATUS "editor: ImGui, as libgui cannot link in this build (game UI is OFF)")
    endif()
endif()
message(STATUS "editor: build/editor is the ${_editor_ui} front end")
if(_editor_ui STREQUAL "imgui")
    set(EDITOR_IMGUI_TARGET editor)
    set(EDITOR_LIBGUI_TARGET editor_libgui)
else()
    set(EDITOR_IMGUI_TARGET editor_imgui)
    set(EDITOR_LIBGUI_TARGET editor)
endif()

# What both front ends link. Kept at build/<name> (not build/src/editor/...).
# ENABLE_EXPORTS: project kits dlopened at Play resolve engine symbols (flecs,
# the C API, logger) from this executable — same as engine_host.
function(editor_front_end target)
    target_include_directories(${target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(${target} PRIVATE
        engine_capi            # engine_runtime, and the C API a project's C kits run on at Play (WO-094)
        engine_cooking         # the CookService: the editor is the cook provider (WO-017, WO-018)
        editor_core)
    set_target_properties(${target} PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}
        ENABLE_EXPORTS ON)
endfunction()

add_executable(${EDITOR_IMGUI_TARGET}
    main.cpp
    imgui/imgui_bgfx.cpp
    ${EDITOR_WINDOW_SOURCES}
)
add_dependencies(${EDITOR_IMGUI_TARGET} editor_imgui_shaders)
if(ENGINE_WINDOW_BACKEND STREQUAL "sdl3")
    target_include_directories(${EDITOR_IMGUI_TARGET} PRIVATE
        ${CMAKE_SOURCE_DIR}/third_party/imgui/backends)
    target_link_libraries(${EDITOR_IMGUI_TARGET} PRIVATE SDL3::SDL3)
endif()
editor_front_end(${EDITOR_IMGUI_TARGET})
target_link_libraries(${EDITOR_IMGUI_TARGET} PRIVATE imgui)

# The editor on libgui (WO-105): libgui draws it through the renderer's
# libgui drawer (engine_libgui_bgfx); no ImGui, no window library named.
if(_editor_libgui)
    add_executable(${EDITOR_LIBGUI_TARGET}
        libgui/main.cpp
        libgui/ui_draw.cpp)
    # engine_libgui_bgfx (and libgui) come with engine_runtime, which links
    # them for game UI: naming them again makes Apple's linker warn.
    editor_front_end(${EDITOR_LIBGUI_TARGET})
endif()
