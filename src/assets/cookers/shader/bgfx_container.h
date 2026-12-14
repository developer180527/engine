#pragma once
// ── bgfx's shader container, written from Slang's output (WO-147) ────────────
//
// bgfx loads a shader as its own container: a magic and version, the varying
// hashes, a table of uniforms and textures, the backend's code, the vertex
// attributes and the uniform buffer's size. bgfx's shaderc writes it from
// `.sc` sources; this writes it from Slang's SPIR-V for ONE entry point, so
// both renderers draw from the same `.slang` sources.
//
// SPIR-V is always the input, because it is what is reflected: names,
// offsets, bindings and attribute locations are read from it with
// SPIRV-Cross. The code in the container is then, per target:
//   Spirv  the SPIR-V itself (bgfx's Vulkan renderer)
//   Metal  SPIRV-Cross's MSL from it, as bgfx's shaderc makes it
//   Dxbc   DXBC that slangc compiled from the same source on Windows (fxc is
//          a Windows library); the table is the SPIR-V's, which is the same
//          layout because the SPIR-V is compiled with -fvk-use-dx-layout
//
// What a source must follow for bgfx (the conventions of bgfx's own SPIR-V,
// src/shader.h: kSpirvVertexBinding and the shifts):
//   - uniforms in ONE `cbuffer UniformBlock`, at vk::binding(0) in a vertex
//     shader and (1) in a fragment shader, members named as the engine's
//     bgfx::createUniform names them (u_params) and only float4, float3x3 or
//     float4x4, or arrays of them;
//   - a sampler of stage n is a texture named `<name>Texture` at binding
//     n + 2 and, if it is sampled, a SamplerState `<name>Sampler` at n + 18
//     (one only loaded has none); the uniform is <name> (s_baseColor), as
//     SAMPLER2D(s_baseColor, n) made it;
//   - vertex inputs are bgfx's attribute names (a_position, a_texcoord0,
//     i_data0), with their HLSL semantics (POSITION; i_data0 is TEXCOORD31,
//     counting down, BGFX_CONFIG_INSTANCE_DATA_FIRST_TEXCOORD) for D3D.
// Anything else is refused by name, here, at build time.
#include <cstdint>
#include <string>
#include <vector>

namespace shadercook {

enum class BgfxTarget : uint8_t { Spirv, Metal, Dxbc };

// bgfx's enum values the container stores, mirrored so the asset path names no
// backend (check_gpu_seam.py); render_pipeline_test holds them to bgfx.h.
namespace bgfxid {
constexpr uint8_t kUniformSampler = 0;         // bgfx::UniformType::Sampler
constexpr uint8_t kUniformVec4 = 2;            //                   Vec4
constexpr uint8_t kUniformMat3 = 3;            //                   Mat3
constexpr uint8_t kUniformMat4 = 4;            //                   Mat4
constexpr uint16_t kTextureFormatUnknown = 41; // bgfx::TextureFormat::Unknown
}  // namespace bgfxid

struct BgfxShaderIn {
    const uint32_t* spirv = nullptr;   // one entry point, SPIR-V 1.3
    size_t words = 0;
    char stage = 'v';                  // 'v' or 'f'
    BgfxTarget target = BgfxTarget::Spirv;
    const uint8_t* dxbc = nullptr;     // Dxbc: the code
    size_t dxbcSize = 0;
};

// The container's bytes, or false and why.
bool bgfxContainer(const BgfxShaderIn& in, std::vector<uint8_t>& out, std::string& error);

}  // namespace shadercook
