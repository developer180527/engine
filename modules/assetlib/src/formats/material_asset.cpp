#include "assetlib/material_asset.h"
#include "assetlib/file_io.h"
#include "../io/mem_reader.h"

#include <cstdio>

namespace assetlib {

namespace {

constexpr uint32_t kMagic   = 0x54414D43;   // 'CMAT'
constexpr uint32_t kVersion = 4;   // v3: MaterialTexture::cooked; v4: ::name

void wr(std::vector<uint8_t>& o, const void* p, size_t n) {
    const auto* b = static_cast<const uint8_t*>(p);
    o.insert(o.end(), b, b + n);
}
void wrU32(std::vector<uint8_t>& o, uint32_t v)           { wr(o, &v, 4); }
void wrStr(std::vector<uint8_t>& o, const std::string& s) {
    wrU32(o, (uint32_t)s.size());
    if (!s.empty()) wr(o, s.data(), s.size());
}

bool rd(MemReader& f, void* p, size_t n) { return f.read(p, n); }
bool rdU32(MemReader& f, uint32_t& v)    { return rd(f, &v, 4); }
bool rdStr(MemReader& f, std::string& s) {
    uint32_t n = 0;
    if (!rdU32(f, n)) return false;
    // Cooked assets travel through a SHARED DDC, so "another machine wrote
    // this" is the threat model — a corrupt length must not allocate a gigabyte.
    if (n > (1u << 20) || n > f.remaining()) return false;
    s.assign(n, '\0');
    return n == 0 || rd(f, s.data(), n);
}

} // namespace

const MaterialUniform* MaterialAsset::findUniform(const std::string& n) const {
    for (const auto& u : uniforms) if (u.name == n) return &u;
    return nullptr;
}
const MaterialTexture* MaterialAsset::findTexture(const std::string& uniform) const {
    for (const auto& t : textures) if (t.uniform == uniform) return &t;
    return nullptr;
}

std::vector<uint8_t> serializeMaterial(const MaterialAsset& m) {
    std::vector<uint8_t> f;
    wrU32(f, kMagic);
    wrU32(f, kVersion);
    wrStr(f, m.name);
    wrStr(f, m.shaderName);
    wrStr(f, m.shaderPath);
    wrU32(f, m.featureMask);
    wrU32(f, m.doubleSided ? 1u : 0u);

    wrU32(f, (uint32_t)m.uniforms.size());
    for (const auto& u : m.uniforms) {
        wrStr(f, u.name);
        wrU32(f, (uint32_t)u.values.size());
        if (!u.values.empty())
            wr(f, u.values.data(), u.values.size() * sizeof(float));
    }

    wrU32(f, (uint32_t)m.textures.size());
    for (const auto& t : m.textures) {
        wrStr(f, t.name);
        wrStr(f, t.uniform);
        wrU32(f, t.stage);
        wrStr(f, t.path);
        wrStr(f, t.fallback);
        wrStr(f, t.cooked);
    }
    return f;
}

bool saveMaterial(const MaterialAsset& m, const std::filesystem::path& outPath) {
    const std::vector<uint8_t> bytes = serializeMaterial(m);
    FILE* f = std::fopen(outPath.string().c_str(), "wb");
    if (!f) return false;
    bool ok = bytes.empty() || std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size();
    ok = (std::fclose(f) == 0) && ok;
    return ok;
}

bool loadMaterial(MaterialAsset& out, const std::filesystem::path& inPath) {
    std::vector<uint8_t> bytes;
    if (!readFile(inPath, bytes)) return false;
    return parseMaterial(out, bytes.data(), bytes.size());
}

bool parseMaterial(MaterialAsset& out, const void* data, size_t size) {
    MemReader f(static_cast<const uint8_t*>(data), size);
    auto fail = [&] { out = {}; return false; };

    uint32_t magic = 0, version = 0, flag = 0, n = 0;
    if (!rdU32(f, magic) || magic != kMagic)       return fail();
    if (!rdU32(f, version) || version != kVersion) return fail();
    if (!rdStr(f, out.name))       return fail();
    if (!rdStr(f, out.shaderName)) return fail();
    if (!rdStr(f, out.shaderPath)) return fail();
    if (!rdU32(f, out.featureMask)) return fail();
    if (!rdU32(f, flag))            return fail();
    out.doubleSided = flag != 0;

    if (!rdU32(f, n) || n > 256) return fail();
    out.uniforms.resize(n);
    for (auto& u : out.uniforms) {
        if (!rdStr(f, u.name)) return fail();
        uint32_t count = 0;
        if (!rdU32(f, count) || count > (1u << 16)) return fail();
        // Uniform data is uploaded as vec4 registers; a block that isn't a
        // multiple of 4 would make the register count ambiguous and read past
        // the vector on upload.
        if (count % 4 != 0) return fail();
        u.values.resize(count);
        if (count && !rd(f, u.values.data(), count * sizeof(float))) return fail();
    }

    if (!rdU32(f, n) || n > 256) return fail();
    out.textures.resize(n);
    for (auto& t : out.textures) {
        if (!rdStr(f, t.name) || t.name.empty() || !rdStr(f, t.uniform) || !rdU32(f, t.stage) || !rdStr(f, t.path)
            || !rdStr(f, t.fallback) || !rdStr(f, t.cooked))
            return fail();
    }

    return true;
}

} // namespace assetlib
