# ── editor — the ImGui editor application ────────────────────────────────────
# The only target that links ImGui. Everything engine-side comes from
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

# libgui's renderer (WO-104): libgui's frames drawn with bgfx, for the editor
# moving to libgui (WO-105). A library of its own so its test links it without
# the editor. The shaders are a port of libgui's ui.wgsl at one contract
# version (libgui_bgfx.h), compiled for the same profiles as the ImGui ones.
set(EDITOR_LIBGUI_SHADER_DIR ${CMAKE_CURRENT_SOURCE_DIR}/libgui/shaders)
foreach(_kind VERTEX FRAGMENT)
    if(_kind STREQUAL "VERTEX")
        set(_src ${EDITOR_LIBGUI_SHADER_DIR}/vs_libgui.sc)
    else()
        set(_src ${EDITOR_LIBGUI_SHADER_DIR}/fs_libgui.sc)
    endif()
    bgfx_compile_shaders(
        TYPE ${_kind}
        SHADERS ${_src}
        VARYING_DEF ${EDITOR_LIBGUI_SHADER_DIR}/varying.def.sc
        OUTPUT_DIR ${SHADER_OUTPUT_DIR}
        INCLUDE_DIRS ${BGFX_SHADER_INCLUDES}
        AS_HEADERS
        OUT_FILES_VAR _libgui_${_kind}_outputs)
endforeach()
add_custom_target(editor_libgui_shaders
    DEPENDS ${_libgui_VERTEX_outputs} ${_libgui_FRAGMENT_outputs}
    SOURCES ${EDITOR_LIBGUI_SHADER_DIR}/vs_libgui.sc
            ${EDITOR_LIBGUI_SHADER_DIR}/fs_libgui.sc
            ${EDITOR_LIBGUI_SHADER_DIR}/varying.def.sc)
add_library(editor_libgui STATIC libgui/libgui_bgfx.cpp)
add_dependencies(editor_libgui editor_libgui_shaders)
target_include_directories(editor_libgui PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}
                                         PRIVATE ${SHADER_OUTPUT_DIR})
target_link_libraries(editor_libgui PUBLIC bgfx bx engine::libgui)

add_executable(editor
    main.cpp
    imgui/imgui_bgfx.cpp
    ${EDITOR_WINDOW_SOURCES}
)
add_dependencies(editor editor_imgui_shaders)

if(ENGINE_WINDOW_BACKEND STREQUAL "sdl3")
    target_include_directories(editor PRIVATE
        ${CMAKE_SOURCE_DIR}/third_party/imgui/backends)
    target_link_libraries(editor PRIVATE SDL3::SDL3)
endif()

target_include_directories(editor PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(editor PRIVATE
    engine_capi            # engine_runtime, and the C API a project's C kits run on at Play (WO-094)
    engine_cooking         # the CookService: the editor is the cook provider (WO-017, WO-018)
    editor_core
    imgui
)

# Keep the binary at build/editor (not build/src/editor/editor).
# ENABLE_EXPORTS: project kits dlopened at Play resolve engine symbols (flecs,
# the C API, logger) from this executable — same as engine_host.
set_target_properties(editor PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}
    ENABLE_EXPORTS ON
)
