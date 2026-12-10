#include "assets/cookers/shader/bgfx_container.h"

// What bgfx reads is mirrored here from its sources (bgfx is not editable):
// the container from tools/shaderc (shaderc.cpp, shaderc_spirv.cpp,
// shaderc_metal.cpp, shaderc_hlsl.cpp) and its readers (bgfx_p.h, ShaderVK,
// ShaderMtl, ShaderD3D11); the ids from src/vertexlayout.cpp and
// src/shader.cpp, which bgfx keeps stable on purpose.
#include <spirv_msl.hpp>

#include <algorithm>
#include <cstring>

namespace shadercook {
namespace {

constexpr uint8_t kShaderBinVersion = 14;           // BGFX_SHADER_BIN_VERSION (scripts/check_bgfx_container.py)
constexpr uint8_t kUniformFragmentBit = 0x10;        // bgfx_p.h
constexpr uint8_t kUniformSamplerBit = 0x20;
constexpr uint32_t kVertexBinding = 0;               // shader.h: kSpirvVertexBinding
constexpr uint32_t kFragmentBinding = 1;             //           kSpirvFragmentBinding
constexpr uint32_t kBindShift = 2;                   //           kSpirvBindShift
constexpr uint32_t kSamplerShift = 16;               //           kSpirvSamplerShift
constexpr uint32_t kMaxSamplers = 16;                // BGFX_CONFIG_MAX_TEXTURE_SAMPLERS

// bgfx::Attrib in order, with the id its container stores (vertexlayout.cpp).
struct AttribId { const char* name; uint16_t id; };
constexpr AttribId kAttribs[] = {
    {"a_position", 0x0001},  {"a_normal", 0x0002},     {"a_tangent", 0x0003},   {"a_bitangent", 0x0004},
    {"a_color0", 0x0005},    {"a_color1", 0x0006},     {"a_color2", 0x0018},    {"a_color3", 0x0019},
    {"a_indices", 0x000e},   {"a_weight", 0x000f},     {"a_texcoord0", 0x0010}, {"a_texcoord1", 0x0011},
    {"a_texcoord2", 0x0012}, {"a_texcoord3", 0x0013},  {"a_texcoord4", 0x0014}, {"a_texcoord5", 0x0015},
    {"a_texcoord6", 0x0016}, {"a_texcoord7", 0x0017},
};
constexpr uint16_t kInstanceDataId = 0x0100;          // vertexlayout.cpp

struct Uniform {
    std::string name;
    uint8_t type = 0;
    uint16_t num = 0, regIndex = 0, regCount = 0;
    uint8_t texComponent = 0, texDimension = 0;
    uint16_t texFormat = 0;
};

struct Writer {
    std::vector<uint8_t>& out;
    template <class T> void put(T v) {
        const auto* p = reinterpret_cast<const uint8_t*>(&v);
        out.insert(out.end(), p, p + sizeof(T));
    }
    void bytes(const void* p, size_t n) {
        const auto* b = static_cast<const uint8_t*>(p);
        out.insert(out.end(), b, b + n);
    }
};

// A name as the source wrote it: Slang's GLSL route appends `_<n>` to every
// name it emits (u_params_0), so a trailing `_<digits>` is taken off. A
// source's own names therefore never end in `_<digits>` (u_lights, not u_l_1).
std::string sourceName(const std::string& n) {
    size_t end = n.size();
    while (end > 0 && n[end - 1] >= '0' && n[end - 1] <= '9') --end;
    if (end < n.size() && end > 0 && n[end - 1] == '_') return n.substr(0, end - 1);
    return n;
}

bool hasSuffix(const std::string& s, const char* suffix, std::string& stem) {
    const size_t n = std::strlen(suffix);
    if (s.size() <= n || s.compare(s.size() - n, n, suffix) != 0) return false;
    stem = s.substr(0, s.size() - n);
    return true;
}

// An input's bgfx name and container id: the attribute or instance data
// name the variable's name ends with (Slang prefixes the parameter's, as
// `i_a_position` or `i.a_position`), or none.
bool attribId(const std::string& variable, std::string& name, uint16_t& id) {
    const std::string v = sourceName(variable);
    auto endsWith = [&](const std::string& n) {
        return v == n || (v.size() > n.size() && v.compare(v.size() - n.size(), n.size(), n) == 0 &&
                          (v[v.size() - n.size() - 1] == '_' || v[v.size() - n.size() - 1] == '.'));
    };
    for (const AttribId& a : kAttribs)
        if (endsWith(a.name)) { name = a.name; id = a.id; return true; }
    for (uint16_t i = 0; i < 5; ++i)
        if (endsWith("i_data" + std::to_string(i))) {
            name = "i_data" + std::to_string(i);
            id = uint16_t(kInstanceDataId + i);
            return true;
        }
    return false;
}

uint8_t dimensionId(const spirv_cross::SPIRType::ImageType& im) {   // shader.cpp's ids
    switch (im.dim) {
        case spv::Dim1D: return 0x01;
        case spv::Dim2D: return im.ms ? (im.arrayed ? 0x08 : 0x07) : (im.arrayed ? 0x03 : 0x02);
        case spv::DimCube: return im.arrayed ? 0x05 : 0x04;
        case spv::Dim3D: return 0x06;
        default: return 0x02;
    }
}

uint8_t componentId(const spirv_cross::Compiler& c, const spirv_cross::SPIRType::ImageType& im) {
    if (im.depth) return 0x03;
    switch (c.get_type(im.type).basetype) {
        case spirv_cross::SPIRType::Int: return 0x01;
        case spirv_cross::SPIRType::UInt: return 0x02;
        default: return 0x00;
    }
}

// The interface between stages, for bgfx's hashIn/hashOut: a program is made
// only when the vertex shader's output hash is the fragment shader's input
// hash, so a pair whose varyings disagree is refused there too.
uint32_t interfaceHash(const spirv_cross::Compiler& c, const spirv_cross::SmallVector<spirv_cross::Resource>& vars) {
    std::vector<uint32_t> keys;
    for (const auto& r : vars) {
        const auto& t = c.get_type(r.type_id);
        keys.push_back(c.get_decoration(r.id, spv::DecorationLocation) << 8 | t.vecsize << 4 | t.columns);
    }
    std::sort(keys.begin(), keys.end());
    uint32_t h = 2166136261u;   // FNV-1a
    for (uint32_t k : keys)
        for (int b = 0; b < 4; ++b) h = (h ^ ((k >> (8 * b)) & 0xff)) * 16777619u;
    return h ? h : 1;
}

}  // namespace

bool bgfxContainer(const BgfxShaderIn& in, std::vector<uint8_t>& out, std::string& error) {
    out.clear();
    if (!in.spirv || in.words < 5 || (in.stage != 'v' && in.stage != 'f')) {
        error = "no SPIR-V, or a stage other than vertex or fragment";
        return false;
    }
    if (in.target == BgfxTarget::Dxbc && (!in.dxbc || in.dxbcSize == 0)) {
        error = "a D3D container needs the DXBC slangc compiled";
        return false;
    }
    const bool fragment = in.stage == 'f';
    spirv_cross::Compiler refl(in.spirv, in.words);
    const spirv_cross::ShaderResources res = refl.get_shader_resources();
    std::vector<Uniform> uniforms;
    uint16_t size = 0;

    // ── The uniform block ────────────────────────────────────────────────
    if (res.uniform_buffers.size() > 1) {
        error = "more than one uniform buffer: bgfx takes one `cbuffer UniformBlock`";
        return false;
    }
    for (const auto& ub : res.uniform_buffers) {
        const uint32_t binding = refl.get_decoration(ub.id, spv::DecorationBinding);
        const uint32_t want = fragment ? kFragmentBinding : kVertexBinding;
        if (binding != want || refl.get_decoration(ub.id, spv::DecorationDescriptorSet) != 0) {
            error = "the uniform block is at binding " + std::to_string(binding) + "; a " +
                    (fragment ? "fragment" : "vertex") + " shader's is at " + std::to_string(want) + ", set 0";
            return false;
        }
        const auto& block = refl.get_type(ub.base_type_id);
        for (uint32_t m = 0; m < block.member_types.size(); ++m) {
            const auto& t = refl.get_type(block.member_types[m]);
            Uniform u;
            u.name = sourceName(refl.get_member_name(ub.base_type_id, m));
            const bool isFloat = t.basetype == spirv_cross::SPIRType::Float;
            if (isFloat && t.vecsize == 4 && t.columns == 1) u.type = bgfxid::kUniformVec4;
            else if (isFloat && t.vecsize == 3 && t.columns == 3) u.type = bgfxid::kUniformMat3;
            else if (isFloat && t.vecsize == 4 && t.columns == 4) u.type = bgfxid::kUniformMat4;
            else {
                error = "uniform '" + u.name + "' is not a float4, float3x3 or float4x4 (or an array of them)";
                return false;
            }
            if (t.array.size() > 1) {
                error = "uniform '" + u.name + "' is an array of arrays";
                return false;
            }
            u.num = uint16_t(t.array.empty() ? 1 : t.array[0]);
            u.regIndex = uint16_t(refl.type_struct_member_offset(block, m));
            u.regCount = uint16_t(u.num * (u.type == bgfxid::kUniformVec4 ? 1 : u.type == bgfxid::kUniformMat3 ? 3 : 4));
            size = std::max<uint16_t>(size, uint16_t(u.regIndex + u.regCount * 16));
            uniforms.push_back(u);
        }
    }
    if (!res.storage_buffers.empty() || !res.storage_images.empty() || !res.sampled_images.empty()) {
        error = "storage buffers, storage images and combined samplers are not taken: "
                "a sampler is a <name>Texture and a <name>Sampler";
        return false;
    }

    // ── Samplers: a texture and its sampler state, one stage each ─────────
    for (const auto& s : res.separate_samplers) {
        std::string stem;
        bool found = false;
        if (hasSuffix(sourceName(refl.get_name(s.id)), "Sampler", stem))
            for (const auto& img : res.separate_images) found |= sourceName(refl.get_name(img.id)) == stem + "Texture";
        if (!found) {
            error = "sampler '" + refl.get_name(s.id) + "' is not <name>Sampler beside a <name>Texture";
            return false;
        }
    }
    for (const auto& img : res.separate_images) {
        std::string stem;
        if (!hasSuffix(sourceName(refl.get_name(img.id)), "Texture", stem)) {
            error = "texture '" + sourceName(refl.get_name(img.id)) + "' is not named <sampler>Texture";
            return false;
        }
        const uint32_t binding = refl.get_decoration(img.id, spv::DecorationBinding);
        if (binding < kBindShift || binding >= kBindShift + kMaxSamplers) {
            error = "texture '" + stem + "' is at binding " + std::to_string(binding) + "; stage n is at n + 2";
            return false;
        }
        // Its sampler, if it is sampled (a texture only loaded has none).
        for (const auto& s : res.separate_samplers) {
            std::string sstem;
            if (hasSuffix(sourceName(refl.get_name(s.id)), "Sampler", sstem) && sstem == stem &&
                refl.get_decoration(s.id, spv::DecorationBinding) != binding + kSamplerShift) {
                error = "sampler '" + stem + "Sampler' is not at binding " + std::to_string(binding + kSamplerShift);
                return false;
            }
        }
        const auto& im = refl.get_type(img.type_id).image;
        Uniform u;
        u.name = stem;
        u.texDimension = dimensionId(im);
        u.texFormat = bgfxid::kTextureFormatUnknown;
        const uint16_t stage = uint16_t(binding - kBindShift);
        switch (in.target) {
            case BgfxTarget::Spirv:   // shaderc_spirv.cpp: the binding is the register
                u.type = bgfxid::kUniformSampler | kUniformSamplerBit;
                u.regIndex = uint16_t(binding);
                u.texComponent = componentId(refl, im);
                break;
            case BgfxTarget::Metal:   // shaderc_metal.cpp: Metal reflects the rest
                u.type = bgfxid::kUniformSampler;
                break;
            case BgfxTarget::Dxbc:    // shaderc_hlsl.cpp: t<stage>, s<stage>
                u.type = bgfxid::kUniformSampler | kUniformSamplerBit;
                u.num = 1;
                u.regIndex = stage;
                u.regCount = 1;
                break;
        }
        uniforms.push_back(u);
    }

    // ── Vertex attributes, in location order ─────────────────────────────
    std::vector<std::pair<uint32_t, spirv_cross::Resource>> inputs;
    if (!fragment)
        for (const auto& r : res.stage_inputs)
            inputs.push_back({refl.get_decoration(r.id, spv::DecorationLocation), r});
    std::sort(inputs.begin(), inputs.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    std::vector<uint16_t> attrs;
    for (size_t i = 0; i < inputs.size(); ++i) {
        std::string name;
        uint16_t id = 0;
        if (!attribId(refl.get_name(inputs[i].second.id), name, id)) {
            name = refl.get_name(inputs[i].second.id);
            error = "vertex input '" + name + "' is not a bgfx attribute (a_position, a_texcoord0, i_data0, ...)";
            return false;
        }
        if (inputs[i].first != i) {   // ShaderVK: an attribute's location is its place in this list
            error = "vertex input '" + name + "' is at location " + std::to_string(inputs[i].first) +
                    "; bgfx needs locations 0, 1, 2, ... in order";
            return false;
        }
        attrs.push_back(id);
    }

    // ── The code ──────────────────────────────────────────────────────────
    std::string msl;
    if (in.target == BgfxTarget::Metal) {
        spirv_cross::CompilerMSL c(in.spirv, in.words);
        auto opt = c.get_msl_options();
        opt.platform = spirv_cross::CompilerMSL::Options::macOS;
        opt.set_msl_version(3, 0);   // shaderc's "metal" profile
        c.set_msl_options(opt);
        const auto model = c.get_execution_model();
        for (const auto& ep : c.get_entry_points_and_stages()) c.rename_entry_point(ep.name, "xlatMtlMain", ep.execution_model);
        const auto r = c.get_shader_resources();
        spirv_cross::MSLResourceBinding b;
        b.stage = model;
        for (const auto& ub : r.uniform_buffers) {
            b.desc_set = 0;
            b.binding = refl.get_decoration(ub.id, spv::DecorationBinding);
            b.msl_buffer = 0;
            c.add_msl_resource_binding(b);
            c.set_name(ub.id, "_mtl_u");
            // bgfx's Metal reflection finds uniforms by these names.
            const auto& block = c.get_type(ub.base_type_id);
            for (uint32_t m = 0; m < block.member_types.size(); ++m)
                c.set_member_name(ub.base_type_id, m, sourceName(c.get_member_name(ub.base_type_id, m)));
        }
        for (const auto& img : r.separate_images) {
            b.desc_set = 0;
            b.binding = c.get_decoration(img.id, spv::DecorationBinding);
            b.msl_texture = b.binding - kBindShift;
            c.add_msl_resource_binding(b);
            std::string stem;
            if (hasSuffix(sourceName(c.get_name(img.id)), "Texture", stem)) c.set_name(img.id, stem);
        }
        for (const auto& s : r.separate_samplers) {
            b.desc_set = 0;
            b.binding = c.get_decoration(s.id, spv::DecorationBinding);
            b.msl_sampler = b.binding - kBindShift - kSamplerShift;
            c.add_msl_resource_binding(b);
        }
        // ProgramMtl finds attributes by these names.
        for (const auto& i : r.stage_inputs) {
            std::string name;
            uint16_t id = 0;
            if (!fragment && attribId(c.get_name(i.id), name, id)) c.set_name(i.id, name);
        }
        msl = c.compile();
    }

    Writer w{out};
    const uint32_t magic = uint32_t(fragment ? 'F' : 'V') | uint32_t('S') << 8 | uint32_t('H') << 16 |
                           uint32_t(kShaderBinVersion) << 24;
    w.put(magic);
    const uint32_t varyings = fragment ? interfaceHash(refl, res.stage_inputs) : interfaceHash(refl, res.stage_outputs);
    uint32_t vertexInputs = 0;
    for (uint16_t id : attrs) vertexInputs = (vertexInputs ^ id) * 16777619u;
    w.put(fragment ? varyings : vertexInputs);   // hashIn
    w.put(fragment ? 0u : varyings);             // hashOut; 0 for a fragment: no gl_FragData check
    w.put(uint32_t(0));                          // raw bindings: srv mask
    w.put(uint32_t(0));                          //               uav mask
    w.put(uint16_t(uniforms.size()));
    for (const Uniform& u : uniforms) {
        w.put(uint8_t(u.name.size()));
        w.bytes(u.name.data(), u.name.size());
        w.put(uint8_t(u.type | (fragment ? kUniformFragmentBit : 0)));
        w.put(u.num);
        w.put(u.regIndex);
        w.put(u.regCount);
        w.put(u.texComponent);
        w.put(u.texDimension);
        w.put(u.texFormat);
    }
    switch (in.target) {
        case BgfxTarget::Spirv:
            w.put(uint32_t(in.words * 4));
            w.bytes(in.spirv, in.words * 4);
            break;
        case BgfxTarget::Metal:
            w.put(uint32_t(msl.size()));
            w.bytes(msl.data(), msl.size());
            break;
        case BgfxTarget::Dxbc:
            w.put(uint32_t(in.dxbcSize));
            w.bytes(in.dxbc, in.dxbcSize);
            break;
    }
    w.put(uint8_t(0));
    w.put(uint8_t(attrs.size()));
    for (uint16_t id : attrs) w.put(in.target == BgfxTarget::Metal && id >= kInstanceDataId ? uint16_t(0xffff) : id);
    w.put(size);
    return true;
}

}  // namespace shadercook
