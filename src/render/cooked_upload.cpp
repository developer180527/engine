// cooked_upload.h says what this is and who shares it.
#include "render/cooked_upload.h"

#include "core/logger.h"
#include "render/asset_registry.h"
#include "render/gpu.h"
#include "render/material.h"
#include "render/material_registry.h"
#include "render/mesh.h"
#include "render/skinned_vertex.h"
#include "render/texture.h"
#include "render/texture_registry.h"
#include "render/vertex.h"
#include "render/texture_colour.h"

#include <atomic>

// ── The colour-space rule every cooked upload shares — see texture_colour.h ──
gpu::ColourSpace cookedColourSpace(const assetlib::TextureHeader& h,
                                   const char* name) {
    if (h.colourSpace == assetlib::kTexColourLegacy) {
        static std::atomic_flag warned = ATOMIC_FLAG_INIT;
        if (!warned.test_and_set())
            LOG_WARN("Assets", "%s was cooked before textures recorded "
                     "their colour space (ctex v%u) — sampling it as linear, so "
                     "colour textures render too bright. Re-cook the project. "
                     "(Reported once.)", name, h.version);
        return gpu::ColourSpace::Linear;
    }
    if (h.colourSpace != assetlib::kTexColourSrgb) return gpu::ColourSpace::Linear;
    if (!gpu::textureFormatSupported(h.format, gpu::ColourSpace::Srgb) &&
        gpu::textureFormatSupported(h.format, gpu::ColourSpace::Linear))
        return gpu::ColourSpace::Linear;
    return gpu::ColourSpace::Srgb;
}

namespace cooked {

TextureHandle uploadTexture(const assetlib::TextureAsset& tex, const char* name, TextureRegistry& textures,
                            std::string& why) {
    // Pre-checked, so the staging copy is never spent on a payload
    // createTexture2D would refuse (render/gpu.h).
    const gpu::ColourSpace cs = cookedColourSpace(tex.header, name);
    if (!gpu::textureFormatSupported(tex.header.format, cs)) {
        why = "unsupported texture format";
        return {};
    }
    const uint32_t mips = tex.header.mipCount ? tex.header.mipCount : 1;
    if (!gpu::textureSizeMatches(tex.header.width, tex.header.height, mips, tex.header.format, tex.pixels.size())) {
        why = "texture payload does not match its header (truncated or damaged; re-cook)";
        return {};
    }
    gpu::TextureHandle th = gpu::createTexture2D(uint16_t(tex.header.width), uint16_t(tex.header.height),
                                                 uint16_t(mips), tex.header.format, cs,
                                                 gpu::copy(tex.pixels.data(), uint32_t(tex.pixels.size())));
    if (!th.valid()) {
        why = "GPU texture creation failed";
        return {};
    }
    TextureHandle h = textures.addTexture(Texture(th, uint16_t(tex.header.width), uint16_t(tex.header.height)));
    if (!h.valid()) why = "the texture registry is full";
    return h;
}

namespace {

// Buffers for one level's bytes, or both invalid.
bool makeBuffers(const std::vector<uint8_t>& v, const std::vector<uint8_t>& i, uint32_t vertexFlags,
                 uint32_t indexStride, gpu::VertexBufferHandle& vb, gpu::IndexBufferHandle& ib) {
    vb = gpu::createVertexBuffer(gpu::copy(v.data(), uint32_t(v.size())), vertexFlags);
    ib = gpu::createIndexBuffer(gpu::copy(i.data(), uint32_t(i.size())),
                                indexStride == 4 ? gpu::IndexFormat::U32 : gpu::IndexFormat::U16);
    if (vb.valid() && ib.valid()) return true;
    gpu::destroy(vb);
    gpu::destroy(ib);
    return false;
}

// The mesh's material is its FIRST SUBMESH's, not the file's first material:
// it used to be [0], and a single-submesh OBJ drew with Assimp's untextured
// default, white (WO-013, cooked_texture_resolution_test).
MaterialHandle firstMaterial(const std::vector<assetlib::MeshSubmesh>& subs, const std::vector<MaterialHandle>& mats) {
    if (mats.empty()) return {};
    const uint32_t first = subs.empty() ? 0u : subs[0].materialIndex;
    return mats[first < mats.size() ? first : 0u];
}

}  // namespace

bool buildMesh(const assetlib::MeshAsset& asset, const char* name, bool allowSkinned, bool upload,
               AssetRegistry& meshes, MaterialRegistry& materials, const ResolveTexture& resolve, MeshBuild& out,
               std::string& why) {
    out = MeshBuild{};
    const auto& hdr = asset.header;
    // The engine's shaders read two vertex formats; the flags say which.
    // Anything else is a stale cook.
    const bool skinned = hdr.version >= 3 && hdr.boneCount > 0 && hdr.vertexFlags == SkinnedVertex::kVertexFlags;
    if (hdr.vertexFlags != Vertex::kVertexFlags && !skinned) {
        why = "a vertex layout the engine does not draw (stride " + std::to_string(hdr.vertexStride) +
              "): re-cook needed";
        return false;
    }
    if (skinned && !allowSkinned) {
        why = "a skinned mesh, and skinned meshes are not drawn here";
        return false;
    }
    gpu::VertexBufferHandle vb;
    gpu::IndexBufferHandle ib;
    if (upload && !makeBuffers(asset.vertexData, asset.indexData, hdr.vertexFlags, hdr.indexStride, vb, ib)) {
        why = "GPU buffer creation failed";
        return false;
    }
    Mesh mesh(vb, ib, hdr.indexCount);
    mesh.boundsMin = {hdr.boundsMin[0], hdr.boundsMin[1], hdr.boundsMin[2]};
    mesh.boundsMax = {hdr.boundsMax[0], hdr.boundsMax[1], hdr.boundsMax[2]};
    mesh.sourcePath = name;

    // A mesh-embedded material becomes the standard shader's DECLARED form
    // here, so nothing downstream has to know it came from geometry.
    for (const auto& cm : asset.materials) {
        TextureHandle base, norm;
        std::string baseName, normName;
        if (cm.flags & assetlib::kMatFlag_HasBaseColor) {
            base = resolve(cm.baseColorPath);
            baseName = cm.baseColorPath;
        }
        if (cm.flags & assetlib::kMatFlag_HasNormalMap) {
            norm = resolve(cm.normalMapPath);
            normName = cm.normalMapPath;
        }
        Material mat = Material::standard(cm.baseColorFactor, cm.roughness, cm.metallic, base, norm);
        mat.baseColorName = std::move(baseName);
        mat.normalMapName = std::move(normName);
        out.materials.push_back(materials.addMaterial(std::move(mat)));
    }
    mesh.material = firstMaterial(asset.submeshes, out.materials);

    // A skinned mesh with bone maps lists every range, one included: each
    // draw gathers its own range's bones (WO-053).
    const bool boneMaps = skinned && !asset.boneMap.empty();
    if (asset.submeshes.size() > 1 || boneMaps) {
        for (const auto& sub : asset.submeshes) {
            SubmeshRange range;
            range.indexOffset = sub.indexOffset;
            range.indexCount = sub.indexCount;
            range.material = sub.materialIndex < out.materials.size() ? out.materials[sub.materialIndex] : mesh.material;
            if (boneMaps) {
                range.boneMapOffset = sub.boneMapOffset;
                range.boneMapCount = sub.boneMapCount;
            }
            mesh.submeshes.push_back(range);
        }
    }
    if (boneMaps) mesh.boneMap = asset.boneMap;

    out.mesh = meshes.addMesh(std::move(mesh));
    if (!out.mesh.valid()) {   // the registry is full, and said so (WO-115)
        for (MaterialHandle mh : out.materials) materials.removeMaterial(mh);
        out.materials.clear();
        why = "the mesh registry is full";
        return false;
    }
    out.skinned = skinned;
    if (!upload) return true;   // nothing on the GPU, so no LOD chain either
    out.bytes = uint64_t(asset.vertexData.size()) + asset.indexData.size();

    // ── The cooked LOD chain ──
    // Each level a real Mesh with its own buffers (a coarser level costs FEWER
    // triangles, so it cannot share level 0's index buffer), carrying its
    // parent's material groups (cooked v5) resolved against the SAME handles,
    // and level 0's bounds: extraction culls and picks the level from one sphere.
    if (!skinned) {
        for (const auto& lvl : asset.lods) {
            if (lvl.indexData.empty() || lvl.vertexData.empty()) continue;
            gpu::VertexBufferHandle lvb;
            gpu::IndexBufferHandle lib;
            if (!makeBuffers(lvl.vertexData, lvl.indexData, hdr.vertexFlags, hdr.indexStride, lvb, lib)) {
                // Not fatal: extraction walks back toward finer levels and
                // counts the fallback. Losing detail beats losing the object.
                LOG_WARN("Assets", "LOD level buffer creation failed: %s", name);
                break;
            }
            Mesh lm(lvb, lib, lvl.indexCount);
            lm.boundsMin = {hdr.boundsMin[0], hdr.boundsMin[1], hdr.boundsMin[2]};
            lm.boundsMax = {hdr.boundsMax[0], hdr.boundsMax[1], hdr.boundsMax[2]};
            lm.material = firstMaterial(lvl.submeshes, out.materials);
            lm.sourcePath = name;
            for (const auto& sub : lvl.submeshes) {
                SubmeshRange range;
                range.indexOffset = sub.indexOffset;
                range.indexCount = sub.indexCount;
                range.material = sub.materialIndex < out.materials.size() ? out.materials[sub.materialIndex] : lm.material;
                lm.submeshes.push_back(range);
            }
            const MeshHandle lh = meshes.addMesh(std::move(lm));
            if (!lh.valid()) break;
            out.lods.push_back(lh);
            out.bytes += uint64_t(lvl.vertexData.size()) + lvl.indexData.size();
        }
    }
    return true;
}

Material materialFrom(const assetlib::MaterialAsset& ma, const ResolveBind& resolve) {
    Material mat;
    // What distinguishes a .cmat is that it NAMES its shader, which routes it
    // to a program of its own rather than the built-in one.
    mat.shaderName = ma.shaderName;
    mat.featureMask = ma.featureMask;
    mat.doubleSided = ma.doubleSided;
    // Copied verbatim: validating again would be a second, drifting truth.
    mat.blocks.reserve(ma.uniforms.size());
    for (const auto& u : ma.uniforms) mat.blocks.push_back({u.name, u.values});
    mat.textureBinds.reserve(ma.textures.size());
    for (const auto& t : ma.textures) {
        Material::TextureBind bind;
        bind.name = t.name;
        bind.uniform = t.uniform;
        bind.stage = t.stage;
        bind.fallback = t.fallback;
        bind.texture = resolve(t);
        mat.textureBinds.push_back(std::move(bind));
    }
    return mat;
}

assetlib::MaterialAsset materialAsset(const Material& m, const char* name) {
    assetlib::MaterialAsset ma;
    ma.name = name ? name : "";
    ma.shaderName = m.shaderName;
    ma.featureMask = m.featureMask;
    ma.doubleSided = m.doubleSided;
    for (const auto& b : m.blocks) ma.uniforms.push_back({b.name, b.values});
    for (const auto& t : m.textureBinds) {
        assetlib::MaterialTexture mt;
        mt.name = t.name;
        mt.uniform = t.uniform;
        mt.stage = t.stage;
        mt.fallback = t.fallback;
        mt.path = t.path;
        ma.textures.push_back(std::move(mt));
    }
    return ma;
}

void removeMesh(const MeshBuild& b, AssetRegistry& meshes, MaterialRegistry& materials) {
    for (MeshHandle l : b.lods) meshes.removeMesh(l);
    if (b.mesh.valid()) meshes.removeMesh(b.mesh);
    for (MaterialHandle m : b.materials) materials.removeMaterial(m);
}

}  // namespace cooked
