#pragma once
// ── libgui's bgfx shaders, as this build compiled them ───────────────────────
// src/CMakeLists.txt compiles render/ui/shaders/{vs,fs}_libgui.slang for this
// platform's backend into bgfx's container (cmake/EngineSlang.cmake), into
// build/shaders/<profile>/, as pipeline/shader_blobs.h's programs are. Include
// from one translation unit: the arrays are static.
#include <bgfx/bgfx.h>

#if defined(__APPLE__)
#   include "metal/vs_libgui.bin.h"
#   include "metal/fs_libgui.bin.h"
#   define LIBGUI_VS vs_libgui_mtl
#   define LIBGUI_FS fs_libgui_mtl
#elif defined(_WIN32)
#   include "dxbc/vs_libgui.bin.h"
#   include "dxbc/fs_libgui.bin.h"
#   define LIBGUI_VS vs_libgui_dxbc
#   define LIBGUI_FS fs_libgui_dxbc
#else
#   include "spirv/vs_libgui.bin.h"
#   include "spirv/fs_libgui.bin.h"
#   define LIBGUI_VS vs_libgui_spv
#   define LIBGUI_FS fs_libgui_spv
#endif

// libgui's two shaders for this build's backend.
inline bgfx::ShaderHandle libguiVertexShader() {
    return bgfx::createShader(bgfx::makeRef(LIBGUI_VS, sizeof(LIBGUI_VS)));
}
inline bgfx::ShaderHandle libguiFragmentShader() {
    return bgfx::createShader(bgfx::makeRef(LIBGUI_FS, sizeof(LIBGUI_FS)));
}
