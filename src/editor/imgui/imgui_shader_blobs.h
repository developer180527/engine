#pragma once
// ── The ImGui renderer's shaders, as this build compiled them ────────────────
// src/editor/CMakeLists.txt compiles imgui/shaders/{vs,fs}_imgui.slang for
// this platform's backend into bgfx's container (cmake/EngineSlang.cmake),
// under build/shaders/<profile>/ (target editor_imgui_shaders). Include from
// one translation unit per target: the arrays are static.
#include <bgfx/bgfx.h>

#if defined(__APPLE__)
#   include "metal/vs_imgui.bin.h"
#   include "metal/fs_imgui.bin.h"
#   define IMGUI_VS vs_imgui_mtl
#   define IMGUI_FS fs_imgui_mtl
#elif defined(_WIN32)
#   include "dxbc/vs_imgui.bin.h"
#   include "dxbc/fs_imgui.bin.h"
#   define IMGUI_VS vs_imgui_dxbc
#   define IMGUI_FS fs_imgui_dxbc
#else
#   include "spirv/vs_imgui.bin.h"
#   include "spirv/fs_imgui.bin.h"
#   define IMGUI_VS vs_imgui_spv
#   define IMGUI_FS fs_imgui_spv
#endif

// The ImGui renderer's two shaders for this build's backend.
inline bgfx::ShaderHandle imguiVertexShader() {
    return bgfx::createShader(bgfx::makeRef(IMGUI_VS, sizeof(IMGUI_VS)));
}
inline bgfx::ShaderHandle imguiFragmentShader() {
    return bgfx::createShader(bgfx::makeRef(IMGUI_FS, sizeof(IMGUI_FS)));
}
