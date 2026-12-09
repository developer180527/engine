// ── MeshCooker — every mesh format, through the import pipeline ──────────────
//
// A source file is read by the front end that owns its format and becomes an
// imp::ImportedScene; meshcook::cookImportedScene (mesh_backend.cpp) turns that
// into the cooked mesh and its sibling textures. This file only dispatches.
//
//   .gltf .glb                     imp::CgltfFrontend   (WO-012)
//   .fbx .obj .dae .ply .stl ...   imp::AssimpFrontend  (WO-013)
//
// Until WO-012/013 each format had its own complete cook path here, three of
// them, disagreeing on textures, tangents and skinning (imported-scene.md §7.1).
// Nothing in this file names a parser's types any more (audit IMP-01).
//
// MeshCooker::cook is a pure function: the front end owns its parser state and
// the back end writes one unique output, so the cook pipeline runs many cooks
// concurrently.
#include "assets/cookers/mesh/mesh_cooker.h"
#include "assets/cookers/clip/clip_cook.h"
#include "assets/cookers/mesh/mesh_backend.h"
#include "assets/cookers/texture/texture_target.h"
#include "assets/import/frontend_assimp.h"
#include "assets/import/frontend_cgltf.h"

#include <assetlib/texture_asset.h>

#include <cgltf.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>

using namespace assetlib;

SettingsFingerprint MeshCooker::settingsFingerprint(const CookContext&) const {
    // Embedded/material textures share cook::encodeTexture, so the quality
    // tier changes this cooker's .ctex outputs (mirrors texture_encode.cpp).
    const char* hqEnv = std::getenv("COOK_TEX_HQ");
    const bool  hq    = hqEnv && *hqEnv && hqEnv[0] != '0';
    // `target=`: the encoder picks BC, ASTC or ETC2 by COOK_TEX_TARGET for
    // these too. Without it, a mesh cooked for desktop was a shared-cache hit
    // for a phone build, BC textures and all (BUG-0190). An unknown target
    // fails the mesh, as it fails a texture.
    std::string why;
    const cook::TexTarget target = cook::resolveTexTarget(&why);
    if (!why.empty()) return SettingsFingerprint::failed(why);
    // `ctex=`: this cooker writes sibling .ctex files, so the cooked-texture
    // format version keys it too — see TextureCooker::settingsFingerprint. Without
    // it, a v3 bump left every embedded texture as a cached v2 (legacy) sibling.
    return std::string("hq=") + (hq ? "1" : "0")
         + ";target=" + cook::texTargetName(target)
         + ";ctex=" + std::to_string(assetlib::TextureHeader{}.version);
}

void MeshCooker::enumerateOutputs(const std::filesystem::path& primary,
                                  std::vector<std::filesystem::path>& out) const {
    // Read the sibling set back out of the cooked mesh itself. cook() writes
    // each texture as "<content hash>.ctex" and stores that BASENAME in the
    // material record, so the material table is an exact list of what this cook
    // produced — unlike a glob, which would also match stale siblings that an
    // earlier cooker version left behind (nothing prunes .cache).
    assetlib::MeshAsset mesh;
    if (!assetlib::loadMesh(mesh, primary)) return;

    const auto dir = primary.parent_path();
    auto add = [&](const char* name, uint32_t flag, uint32_t flags) {
        if (!(flags & flag) || name[0] == '\0') return;
        auto p = dir / name;
        if (std::find(out.begin(), out.end(), p) == out.end())
            out.push_back(std::move(p));   // materials commonly share a texture
    };
    for (const auto& m : mesh.materials) {
        add(m.baseColorPath, assetlib::kMatFlag_HasBaseColor, m.flags);
        add(m.normalMapPath, assetlib::kMatFlag_HasNormalMap, m.flags);
    }
}

std::vector<std::filesystem::path> MeshCooker::declaredInputs(const CookContext& ctx) const {
    std::vector<std::filesystem::path> out;
    std::string ext = ctx.sourcePath.extension().string();
    for (auto& c : ext) c = (char)std::tolower((unsigned char)c);
    if (ext != ".gltf" && ext != ".glb") return out;

    std::ifstream f(ctx.sourcePath, std::ios::binary);
    if (!f) return out;
    std::string json;
    char head[20] = {};
    f.read(head, sizeof head);
    if (f.gcount() >= 20 && std::memcmp(head, "glTF", 4) == 0) {
        // GLB: 12-byte header, then the JSON chunk's length and type.
        uint32_t len = 0, type = 0;
        std::memcpy(&len, head + 12, 4);
        std::memcpy(&type, head + 16, 4);
        if (type != 0x4E4F534Au || len > (64u << 20)) return out;   // "JSON"; no sane one is 64 MB
        json.resize(len);
        f.read(json.data(), len);
        if ((uint32_t)f.gcount() != len) return out;
    } else {
        json.assign(head, (size_t)f.gcount());
        json.append(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    }
    cgltf_options opts{};
    opts.type = cgltf_file_type_gltf;
    cgltf_data* data = nullptr;
    if (cgltf_parse(&opts, json.data(), json.size(), &data) != cgltf_result_success) return out;
    const std::filesystem::path dir = ctx.sourcePath.parent_path();
    auto add = [&](const char* uri) {
        if (!uri || !*uri || std::strncmp(uri, "data:", 5) == 0 || std::strstr(uri, "://")) return;
        std::string u = uri;
        u.resize(cgltf_decode_uri(u.data()));
        std::filesystem::path p = dir / u;
        if (std::find(out.begin(), out.end(), p) == out.end()) out.push_back(std::move(p));
    };
    for (cgltf_size i = 0; i < data->buffers_count; ++i) add(data->buffers[i].uri);
    for (cgltf_size i = 0; i < data->images_count; ++i) add(data->images[i].uri);
    cgltf_free(data);
    return out;
}

CookResult MeshCooker::cook(const CookContext& ctx) {
    std::string ext = ctx.sourcePath.extension().string();
    for (auto& c : ext) c = (char)std::tolower((unsigned char)c);

    // glTF is cgltf's (Assimp is built without it); everything else is Assimp's.
    const bool gltf = ext == ".gltf" || ext == ".glb";
    imp::ImportResult r = gltf ? imp::CgltfFrontend().importScene(ctx.sourcePath, {})
                               : imp::AssimpFrontend().importScene(ctx.sourcePath, {});
    if (!r) return {.success = false, .error = std::string(gltf ? "glTF: " : "") + r.error().message};
    // Clips and no triangles: an animation file (a Mixamo clip FBX). It cooks
    // as a clip, not a mesh (WO-016; it used to be skipped and cooked only when
    // the editor first played it).
    size_t triangles = 0;
    for (const auto& m : r.scene().meshes) triangles += m.indices.size() / 3;
    if (triangles == 0 && !r.scene().clips.empty()) return clipcook::cookClip(r.scene(), ctx);
    return meshcook::cookImportedScene(r.scene(), ctx);
}
