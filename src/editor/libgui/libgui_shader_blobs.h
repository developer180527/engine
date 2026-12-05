#pragma once
// ── libgui's bgfx shaders, as this build compiled them ───────────────────────
// src/editor/CMakeLists.txt compiles shaders/{vs,fs}_libgui.sc with this
// build's shaderc into build/shaders/<profile>/, the same profiles as the
// ImGui renderer's (see editor/imgui/imgui_shader_blobs.h for why the
// BGFX_PLATFORM_SUPPORTS_* defaults are overridden). Include from one
// translation unit, before any other <bgfx/embedded_shader.h>.

#define BGFX_PLATFORM_SUPPORTS_SPIRV 1
#define BGFX_PLATFORM_SUPPORTS_GLSL  1
#define BGFX_PLATFORM_SUPPORTS_ESSL  1
#if defined(__APPLE__)
#   define BGFX_PLATFORM_SUPPORTS_METAL 1
#else
#   define BGFX_PLATFORM_SUPPORTS_METAL 0
#endif
#if defined(_WIN32)
#   define BGFX_PLATFORM_SUPPORTS_DXBC 1
#   if defined(_M_ARM64) || defined(__aarch64__)
#       define BGFX_PLATFORM_SUPPORTS_DXIL 0
#   else
#       define BGFX_PLATFORM_SUPPORTS_DXIL 1
#   endif
#else
#   define BGFX_PLATFORM_SUPPORTS_DXBC 0
#   define BGFX_PLATFORM_SUPPORTS_DXIL 0
#endif

#ifndef BGFX_PLATFORM_SUPPORTS_WGSL
#   define BGFX_PLATFORM_SUPPORTS_WGSL 0   // the build compiles no WGSL profile
#endif

#include <bgfx/embedded_shader.h>

#include "spirv/vs_libgui.sc.bin.h"
#include "spirv/fs_libgui.sc.bin.h"
#include "glsl/vs_libgui.sc.bin.h"
#include "glsl/fs_libgui.sc.bin.h"
#include "essl/vs_libgui.sc.bin.h"
#include "essl/fs_libgui.sc.bin.h"
#if BGFX_PLATFORM_SUPPORTS_METAL
#   include "metal/vs_libgui.sc.bin.h"
#   include "metal/fs_libgui.sc.bin.h"
#endif
#if BGFX_PLATFORM_SUPPORTS_DXBC
#   include "dxbc/vs_libgui.sc.bin.h"
#   include "dxbc/fs_libgui.sc.bin.h"
#endif
#if BGFX_PLATFORM_SUPPORTS_DXIL
#   include "dxil/vs_libgui.sc.bin.h"
#   include "dxil/fs_libgui.sc.bin.h"
#endif

static const bgfx::EmbeddedShader kLibguiShaders[] = {
    BGFX_EMBEDDED_SHADER(vs_libgui),
    BGFX_EMBEDDED_SHADER(fs_libgui),
    BGFX_EMBEDDED_SHADER_END()
};
