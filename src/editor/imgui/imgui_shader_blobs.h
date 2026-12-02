#pragma once
// ── The ImGui renderer's shaders, as this build compiled them ────────────────
//
// src/editor/CMakeLists.txt compiles bgfx's vs_/fs_ocornut_imgui.sc with this
// build's shaderc (target editor_imgui_shaders), one header per profile under
// build/shaders/<profile>/. They replace checked-in binaries that were shader
// format v11, which bgfx 1.172 refuses, so the editor's UI program failed to
// create after the WO-101 stage 5 update.
//
// bgfx's BGFX_EMBEDDED_SHADER table names one blob per renderer, gated by
// BGFX_PLATFORM_SUPPORTS_*. Its defaults name profiles bgfx's CMake tooling does
// not build here (DXBC on Linux, for one), so they are set to exactly what
// bgfx_compile_shaders' default profiles produce: SPIR-V, GLSL 430 and
// ESSL 300 everywhere; Metal on Apple; DXBC (s_5_0) and DXIL (s_6_0) on
// Windows, with no DXIL on Windows-on-ARM, where shaderc can't make it.
// WGSL is already off build-wide (BGFX_PLATFORM_SUPPORTS_WGSL=0).
//
// Include this BEFORE any other include of <bgfx/embedded_shader.h>, and from
// one translation unit per target: the generated arrays are `static`.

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

#include <bgfx/embedded_shader.h>

#include "spirv/vs_ocornut_imgui.sc.bin.h"
#include "spirv/fs_ocornut_imgui.sc.bin.h"
#include "glsl/vs_ocornut_imgui.sc.bin.h"
#include "glsl/fs_ocornut_imgui.sc.bin.h"
#include "essl/vs_ocornut_imgui.sc.bin.h"
#include "essl/fs_ocornut_imgui.sc.bin.h"
#if BGFX_PLATFORM_SUPPORTS_METAL
#   include "metal/vs_ocornut_imgui.sc.bin.h"
#   include "metal/fs_ocornut_imgui.sc.bin.h"
#endif
#if BGFX_PLATFORM_SUPPORTS_DXBC
#   include "dxbc/vs_ocornut_imgui.sc.bin.h"
#   include "dxbc/fs_ocornut_imgui.sc.bin.h"
#endif
#if BGFX_PLATFORM_SUPPORTS_DXIL
#   include "dxil/vs_ocornut_imgui.sc.bin.h"
#   include "dxil/fs_ocornut_imgui.sc.bin.h"
#endif
