#pragma once
// ── cooked_upload — a cooked mesh or texture, parsed, into the registries ────
// The one place a parsed assetlib asset becomes GPU objects: the runtime's
// AssetService (from files) and forward-bgfx (from acquired bytes, WO-099)
// both build through here, so the two read the same bytes the same way.
//
// Nothing here caches, counts residency or finds files: a texture an embedded
// material names comes from the caller's `resolve`, by the name in the bytes.
#include <assetlib/material_asset.h>
#include <assetlib/mesh_asset.h>
#include <assetlib/texture_asset.h>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "core/handle.h"

struct Material;
class AssetRegistry;
class MaterialRegistry;
class TextureRegistry;

namespace cooked {

// A texture, or invalid with `why` (an unsupported format, a payload that
// does not match its header, the GPU refusing). `name` names it in messages
// and decides a legacy cook's colour space (cookedColourSpace).
TextureHandle uploadTexture(const assetlib::TextureAsset& tex, const char* name, TextureRegistry& textures,
                            std::string& why);

struct MeshBuild {
    MeshHandle mesh;                        // level 0
    std::vector<MeshHandle> lods;           // its cooked LOD chain, coarser each
    std::vector<MaterialHandle> materials;  // the embedded ones, each added here
    bool skinned = false;                   // SkinnedVertex; the caller decodes the skeleton
    uint64_t bytes = 0;                     // vertex and index bytes uploaded, LODs included
};
// The texture an embedded material names (a basename, beside the mesh), or
// invalid for none: drawn with the material's fallback.
using ResolveTexture = std::function<TextureHandle(const char* name)>;
// False, nothing left in the registries, with `why`: a vertex layout the
// engine does not draw, buffers refused, the registry full. `allowSkinned`
// false refuses a skinned mesh too. A LOD level that cannot be made ends the
// chain there, as a warning, never the mesh.
// `upload` false: no GPU buffers and no LODs, the rest as it is (bounds,
// ranges, materials, its file): the engine's mesh when a renderer behind the
// contract draws it from its bytes, or when there is no device (WO-099).
bool buildMesh(const assetlib::MeshAsset& asset, const char* name, bool allowSkinned, bool upload,
               AssetRegistry& meshes, MaterialRegistry& materials, const ResolveTexture& resolve, MeshBuild& out,
               std::string& why);
// A cooked .material as the renderer's Material: its shader by name, its
// blocks verbatim (the cooker resolved and checked them), each texture from
// `resolve` (invalid: its fallback).
using ResolveBind = std::function<TextureHandle(const assetlib::MaterialTexture&)>;
Material materialFrom(const assetlib::MaterialAsset& ma, const ResolveBind& resolve);
// The other way: a Material as a .material's contents, so one made in code
// reaches a renderer as cooked bytes (WO-099). A bound texture has no path to
// name here, so it goes as its fallback.
assetlib::MaterialAsset materialAsset(const Material& m, const char* name);

// What buildMesh added, removed again: the LODs, the mesh, its materials.
void removeMesh(const MeshBuild& b, AssetRegistry& meshes, MaterialRegistry& materials);

}  // namespace cooked
