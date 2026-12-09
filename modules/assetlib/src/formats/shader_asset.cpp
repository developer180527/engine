#include "assetlib/shader_asset.h"
#include "assetlib/file_io.h"
#include "../io/mem_reader.h"

#include <cstdio>
#include <cstring>

namespace assetlib {

namespace {

struct ProfileInfo { const char* name; const char* shadercProfile; const char* platform;
                     const char* renderer; };
const ProfileInfo kProfiles[kProfileCount] = {
    { "metal", "metal", "osx",     "bgfx" },
    { "spirv", "spirv", "linux",   "bgfx" },   // bgfx cooks Vulkan SPIR-V under linux
    { "dx11",  "s_5_0", "windows", "bgfx" },
    { "dx12",  "s_6_0", "windows", "bgfx" },
    // 430, not 150: bgfx's GL renderer requires OpenGL 4.3 since bgfx.cmake
    // v1.172 (bgfx fde9766) and its shaderc no longer knows profile 150.
    { "glsl",  "430",   "linux",   "bgfx" },
    // slangc's, not shaderc's: no shaderc profile or platform.
    { "wgsl",  "",      "",        "wgpu" },
};

constexpr uint32_t kMagic   = 0x44485343;   // 'CSHD'
// 2: the renderer and the entry points (WO-146). 3: the bindings. 4: the
// vertex inputs. An older file is refused; the cooker's version moved with it,
// so it is cooked again.
constexpr uint32_t kVersion = 4;

// ── binary helpers ──────────────────────────────────────────────────────────
void wr(FILE* f, const void* p, size_t n)   { std::fwrite(p, 1, n, f); }
void wrU32(FILE* f, uint32_t v)             { wr(f, &v, 4); }
void wrStr(FILE* f, const std::string& s) {
    wrU32(f, (uint32_t)s.size());
    if (!s.empty()) wr(f, s.data(), s.size());
}

bool rd(MemReader& f, void* p, size_t n) { return f.read(p, n); }
bool rdU32(MemReader& f, uint32_t& v)    { return rd(f, &v, 4); }
bool rdStr(MemReader& f, std::string& s) {
    uint32_t n = 0;
    if (!rdU32(f, n)) return false;
    // A corrupt or hostile length must not turn into a gigabyte allocation.
    // Cooked assets are trusted-ish, but they also travel through a SHARED
    // DDC, so "someone else's machine wrote this" is a real threat model.
    if (n > (1u << 20) || n > f.remaining()) return false;
    s.assign(n, '\0');
    return n == 0 || rd(f, s.data(), n);
}

} // namespace

const char* profileName(uint32_t p) {
    return p < kProfileCount ? kProfiles[p].name : "?";
}
const char* profileRenderer(uint32_t p) {
    return p < kProfileCount ? kProfiles[p].renderer : "?";
}
const char* profileShadercProfile(uint32_t p) {
    return p < kProfileCount ? kProfiles[p].shadercProfile : "";
}
const char* profileShadercPlatform(uint32_t p) {
    return p < kProfileCount ? kProfiles[p].platform : "";
}
bool profileFromName(const std::string& s, uint32_t& out) {
    for (uint32_t i = 0; i < kProfileCount; ++i)
        if (s == kProfiles[i].name) { out = i; return true; }
    return false;
}

bool profileCookableOn(uint32_t os, uint32_t arch, uint32_t profile) {
    // Mirrors bgfx's own guards. Getting this wrong does not fail loudly at
    // cook time — it produces a package that renders nothing on the target,
    // which is exactly the class of bug that reaches players.
    //
    // THE D3D COMPILERS ARE VENDORED PREBUILT x86-64 BINARIES. That single fact
    // drives every arch test below:
    //
    //   bgfx/tools/bin/windows/d3dcompiler_47.dll   PE32+ x86-64   (dx11/DXBC)
    //   bgfx/tools/bin/windows/dxcompiler.dll       PE32+ x86-64   (dx12/DXIL)
    //   bgfx/tools/bin/linux/libdxcompiler.so       ELF    x86-64
    //
    // An arm64 process cannot load an x86-64 library — the Windows emulator
    // switches whole processes, not libraries, and dlopen simply fails. shaderc
    // then dies with "Unable to load DXC compiler" and the ENTIRE shader cook
    // fails: every shader in the project, on that architecture only. If bgfx
    // ever ships arm64 builds, this is the function to revisit.
    if (profile >= kProfileCount) return false;
    // slangc's release runs on every host the engine builds on; whether it is
    // installed is the cooker's question (findSlangc), as shaderc's is.
    if (profile == kProfileWgsl) return true;
    const bool x64 = (arch == kArchX86_64);

    switch (os) {
    case kHostWindows:
        // "Windows hosts do everything" was true of x64 and false of arm64.
        if (profile == kProfileDx11 || profile == kProfileDx12) return x64;
        return true;
    case kHostLinux:
        // d3d4linux covers DXIL (dx12) but never DXBC (dx11) — and DXIL only on
        // x86-64, for the reason above.
        if (profile == kProfileDx11) return false;
        if (profile == kProfileDx12) return x64;
        return true;
    case kHostMacOs:
    default:
        // bgfx guards D3DCompiler on BX_PLATFORM_WINDOWS, so neither D3D
        // profile exists here at any architecture.
        return profile == kProfileMetal || profile == kProfileSpirv
            || profile == kProfileGlsl;
    }
}

bool profileCookableOnThisHost(uint32_t p) {
    // One line, so the host answer and the testable table cannot drift apart.
#if defined(_WIN32)
    constexpr uint32_t kOs = kHostWindows;
#elif defined(__linux__)
    constexpr uint32_t kOs = kHostLinux;
#elif defined(__APPLE__)
    constexpr uint32_t kOs = kHostMacOs;
#else
    constexpr uint32_t kOs = kHostOther;
#endif
#if defined(_M_X64) || defined(_M_AMD64) || defined(__x86_64__) || defined(__amd64__)
    constexpr uint32_t kArch = kArchX86_64;
#else
    constexpr uint32_t kArch = kArchArm64;
#endif
    return profileCookableOn(kOs, kArch, p);
}

uint32_t paramComponents(uint32_t type) {
    switch (type) {
        case kParamFloat: return 1;
        case kParamVec2:  return 2;
        case kParamVec3:  return 3;
        case kParamVec4:
        case kParamColor: return 4;
        default:          return 0;
    }
}
const char* paramTypeName(uint32_t type) {
    switch (type) {
        case kParamFloat: return "float";
        case kParamVec2:  return "vec2";
        case kParamVec3:  return "vec3";
        case kParamVec4:  return "vec4";
        case kParamColor: return "color";
        default:          return "?";
    }
}
bool paramTypeFromName(const std::string& s, uint32_t& out) {
    if (s == "float") { out = kParamFloat; return true; }
    if (s == "vec2")  { out = kParamVec2;  return true; }
    if (s == "vec3")  { out = kParamVec3;  return true; }
    if (s == "vec4")  { out = kParamVec4;  return true; }
    if (s == "color") { out = kParamColor; return true; }
    return false;
}

const ShaderVariant* ShaderAsset::find(uint32_t mask, uint32_t profile) const {
    for (const auto& v : variants)
        if (v.featureMask == mask && v.profile == profile) return &v;
    return nullptr;
}
const ShaderParam* ShaderAsset::findParam(const std::string& n) const {
    for (const auto& p : params) if (p.name == n) return &p;
    return nullptr;
}
const ShaderSampler* ShaderAsset::findSampler(const std::string& n) const {
    for (const auto& s : samplers) if (s.name == n) return &s;
    return nullptr;
}
bool ShaderAsset::featureBit(const std::string& n, uint32_t& outBit) const {
    for (uint32_t i = 0; i < (uint32_t)features.size(); ++i)
        if (features[i] == n) { outBit = 1u << i; return true; }
    return false;
}

bool saveShader(const ShaderAsset& sh, const std::filesystem::path& outPath) {
    FILE* f = std::fopen(outPath.string().c_str(), "wb");
    if (!f) return false;

    wrU32(f, kMagic);
    wrU32(f, kVersion);
    wrStr(f, sh.name);
    wrStr(f, sh.renderer);
    wrStr(f, sh.vsEntry);
    wrStr(f, sh.fsEntry);

    wrU32(f, (uint32_t)sh.features.size());
    for (const auto& s : sh.features) wrStr(f, s);

    wrU32(f, (uint32_t)sh.params.size());
    for (const auto& p : sh.params) {
        wrStr(f, p.name);
        wrU32(f, p.type);
        wrStr(f, p.uniform);
        wrU32(f, p.offset);
        wr(f, p.defaults, sizeof(p.defaults));
    }

    wrU32(f, (uint32_t)sh.samplers.size());
    for (const auto& s : sh.samplers) {
        wrStr(f, s.name);
        wrStr(f, s.uniform);
        wrU32(f, s.stage);
        wrStr(f, s.fallback);
    }

    wrU32(f, (uint32_t)sh.bindings.size());
    for (const auto& b : sh.bindings) {
        wrStr(f, b.name);
        wrU32(f, b.group); wrU32(f, b.binding); wrU32(f, b.kind);
    }

    wrU32(f, (uint32_t)sh.vertexInputs.size());
    for (const auto& v : sh.vertexInputs) { wrU32(f, v.attribute); wrU32(f, v.location); }

    wrU32(f, (uint32_t)sh.variants.size());
    for (const auto& v : sh.variants) {
        wrU32(f, v.featureMask); wrU32(f, v.profile);
        wrU32(f, v.vsOffset);    wrU32(f, v.vsSize);
        wrU32(f, v.fsOffset);    wrU32(f, v.fsSize);
    }

    wrU32(f, (uint32_t)sh.blob.size());
    if (!sh.blob.empty()) wr(f, sh.blob.data(), sh.blob.size());

    const bool ok = std::ferror(f) == 0;
    std::fclose(f);
    return ok;
}

bool loadShader(ShaderAsset& out, const std::filesystem::path& inPath) {
    std::vector<uint8_t> bytes;
    if (!readFile(inPath, bytes)) return false;
    MemReader f{bytes};
    auto fail = [&]{ return false; };

    uint32_t magic = 0, version = 0;
    if (!rdU32(f, magic) || magic != kMagic)   return fail();
    if (!rdU32(f, version) || version != kVersion) return fail();
    if (!rdStr(f, out.name) || !rdStr(f, out.renderer)
        || !rdStr(f, out.vsEntry) || !rdStr(f, out.fsEntry)) return fail();

    uint32_t n = 0;
    if (!rdU32(f, n) || n > kMaxShaderFeatures) return fail();
    out.features.resize(n);
    for (auto& s : out.features) if (!rdStr(f, s)) return fail();

    if (!rdU32(f, n) || n > 4096) return fail();
    out.params.resize(n);
    for (auto& p : out.params) {
        if (!rdStr(f, p.name) || !rdU32(f, p.type) || !rdStr(f, p.uniform)
            || !rdU32(f, p.offset) || !rd(f, p.defaults, sizeof(p.defaults)))
            return fail();
    }

    if (!rdU32(f, n) || n > 256) return fail();
    out.samplers.resize(n);
    for (auto& s : out.samplers) {
        if (!rdStr(f, s.name) || !rdStr(f, s.uniform) || !rdU32(f, s.stage)
            || !rdStr(f, s.fallback))
            return fail();
    }

    if (!rdU32(f, n) || n > 256) return fail();
    out.bindings.resize(n);
    for (auto& b : out.bindings) {
        if (!rdStr(f, b.name) || !rdU32(f, b.group) || !rdU32(f, b.binding)
            || !rdU32(f, b.kind) || b.kind > kBindOther)
            return fail();
    }

    // One per vertex attribute at most: a single bit each, and WebGPU has 16
    // locations.
    if (!rdU32(f, n) || n > 16) return fail();
    out.vertexInputs.resize(n);
    for (auto& v : out.vertexInputs) {
        if (!rdU32(f, v.attribute) || !rdU32(f, v.location) || v.location >= 16
            || v.attribute == 0 || (v.attribute & (v.attribute - 1)) != 0 || v.attribute > 0x80)
            return fail();
    }

    if (!rdU32(f, n) || n > (kProfileCount << kMaxShaderFeatures)) return fail();
    out.variants.resize(n);
    for (auto& v : out.variants) {
        if (!rdU32(f, v.featureMask) || !rdU32(f, v.profile)
            || !rdU32(f, v.vsOffset) || !rdU32(f, v.vsSize)
            || !rdU32(f, v.fsOffset) || !rdU32(f, v.fsSize))
            return fail();
    }

    uint32_t blobSize = 0;
    if (!rdU32(f, blobSize) || blobSize > f.remaining()) return fail();
    out.blob.resize(blobSize);
    if (blobSize && !rd(f, out.blob.data(), blobSize)) return fail();

    // Every variant's slices must lie inside the blob. Without this a
    // truncated or tampered .cshader hands bgfx a pointer past the end of the
    // buffer — and it arrives as a GPU-driver crash with no provenance.
    for (const auto& v : out.variants) {
        const uint64_t vsEnd = (uint64_t)v.vsOffset + v.vsSize;
        const uint64_t fsEnd = (uint64_t)v.fsOffset + v.fsSize;
        if (vsEnd > blobSize || fsEnd > blobSize) { out = {}; return false; }
        // Every variant is the named renderer's: one shader, one renderer.
        if (v.profile >= kProfileCount || out.renderer != kProfiles[v.profile].renderer) {
            out = {}; return false;
        }
    }
    return true;
}

} // namespace assetlib
