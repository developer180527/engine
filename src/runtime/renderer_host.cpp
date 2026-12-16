// renderer_host.h says what this is.
#include "runtime/renderer_host.h"

#include <algorithm>

#include <assetlib/material_asset.h>

#include "core/content/content_mount.h"
#include "core/logger.h"
#include "render/asset_registry.h"
#include "render/cooked_upload.h"
#include "render/material.h"
#include "render/material_registry.h"
#include "render/mesh.h"
#include "runtime/runtime.h"
#include "runtime/runtime_context.h"
#include "runtime/services/asset_service.h"
#include "animation/skeleton_registry.h"
#include "animation/skin_palette.h"
#include "components/skinned_mesh.h"

RendererHost::Sources RendererHost::sourcesOf(EngineRuntime& rt) {
    Sources s;
    s.meshPath = [&rt](uint32_t id) {
        const Mesh* m = rt.ctx().assets.meshRecord(MeshHandle{id});   // buffers or not
        return m ? std::filesystem::path(m->sourcePath) : std::filesystem::path{};
    };
    s.materialPath = [&rt](uint32_t id) { return rt.assetService().cookedMaterialPath(MaterialHandle{id}); };
    s.materialBytes = [&rt](uint32_t id, std::vector<uint8_t>& out) {
        const Material* m = rt.ctx().materials.getMaterial(MaterialHandle{id});
        if (!m) return false;
        out = assetlib::serializeMaterial(cooked::materialAsset(*m, ("material " + std::to_string(id)).c_str()));
        return true;
    };
    // The palette the animator last wrote, never past its slot or skeleton
    // (as the IRenderer path reads it, scene_extractor.cpp).
    s.pose = [&rt](EngEntity e, const float*& matrices, uint32_t& bones) {
        flecs::world& w = rt.simWorld();
        if (!e || !w.is_alive(flecs::entity_t(e))) return false;
        const SkinnedMesh* skin = flecs::entity(w, flecs::entity_t(e)).try_get<SkinnedMesh>();
        if (!skin || !skin->hasSkinMatrices || !rt.ctx().skeletons) return false;
        const Skeleton* skel = rt.ctx().skeletons->get(skin->skeleton);
        const float* palette = anim::skinPalettes().at(skin->paletteSlot);
        if (!skel || !palette) return false;
        const int held = anim::SkinPalettePool::bonesAt(skin->paletteSlot);
        const int n = skel->boneCount() < held ? skel->boneCount() : held;
        if (n <= 0) return false;
        matrices = palette;
        bones = uint32_t(n);
        return true;
    };
    return s;
}

RendererHost::RendererHost(Sources sources) : m_sources(std::move(sources)) {
    m_table.struct_size = sizeof m_table;
    m_table.user = this;
    m_table.acquire_asset = [](void* u, EngAsset a, EngAssetBytes* out) {
        return static_cast<RendererHost*>(u)->acquire(a, out);
    };
    m_table.release_asset = [](void* u, EngAsset a) { static_cast<RendererHost*>(u)->release(a); };
    m_table.find_asset = [](void* u, EngAssetKind kind, const char* path, EngAsset* out) {
        return static_cast<RendererHost*>(u)->find(kind, path, out);
    };
    m_table.get_pose = [](void* u, EngEntity e, const float** matrices, uint32_t* bones) -> EngResult {
        auto* h = static_cast<RendererHost*>(u);
        if (!matrices || !bones) return ENG_ERROR_INVALID_ARGUMENT;
        *matrices = nullptr;
        *bones = 0;
        if (!h->m_extracting) return ENG_ERROR_REFUSED;
        const float* m = nullptr;
        uint32_t n = 0;
        if (!h->m_sources.pose || !h->m_sources.pose(e, m, n) || !m || !n) return ENG_ERROR_NOT_FOUND;
        *matrices = m;
        *bones = n;
        return ENG_OK;
    };
}

std::filesystem::path RendererHost::pathOf(EngAsset a) const {
    const uint32_t id = ENG_ASSET_ID_OF(a);
    switch (ENG_ASSET_KIND_OF(a)) {
        case ENG_ASSET_KIND_MESH: return m_sources.meshPath ? m_sources.meshPath(id) : std::filesystem::path{};
        case ENG_ASSET_KIND_MATERIAL:
            return m_sources.materialPath ? m_sources.materialPath(id) : std::filesystem::path{};
        default: return id && id <= m_found.size() ? m_found[id - 1] : std::filesystem::path{};
    }
}

EngResult RendererHost::acquire(EngAsset a, EngAssetBytes* out) {
    if (!out || out->struct_size < sizeof(EngAssetBytes)) return ENG_ERROR_INVALID_ARGUMENT;
    auto it = m_entries.find(a);
    if (it == m_entries.end() || (it->second.holds == 0 && it->second.stale)) {
        const std::filesystem::path path = pathOf(a);
        std::vector<uint8_t> bytes;
        std::string name = path.generic_string();
        if (path.empty() && ENG_ASSET_KIND_OF(a) == ENG_ASSET_KIND_MATERIAL && m_sources.materialBytes &&
            m_sources.materialBytes(ENG_ASSET_ID_OF(a), bytes)) {
            name = "material " + std::to_string(ENG_ASSET_ID_OF(a)) + " (made in code)";
        } else if (path.empty() || path.string().rfind("engine://", 0) == 0 ||   // a built-in mesh is no file
                   !content::mount().read(path, bytes)) {
            return ENG_ERROR_NOT_FOUND;
        }
        Entry& e = m_entries[a];
        e.path = path;
        e.name = std::move(name);
        e.bytes = std::move(bytes);
        e.stale = false;
        ++e.revision;
        it = m_entries.find(a);
    }
    Entry& e = it->second;
    out->kind = ENG_ASSET_KIND_OF(a);
    out->size = e.bytes.size();
    out->bytes = e.bytes.data();
    out->revision = e.revision;
    out->profile = kProfile;
    out->name = e.name.c_str();
    ++e.holds;
    return ENG_OK;
}

void RendererHost::release(EngAsset a) {
    auto it = m_entries.find(a);
    if (it == m_entries.end() || it->second.holds == 0) {
        LOG_WARN("RendererHost", "release_asset(0x%08x) with no acquire held", a);
        return;
    }
    Entry& e = it->second;
    // The bytes go with the last hold: the GPU has its copy, and a later
    // acquire reads the file as it then is.
    if (--e.holds == 0) {
        e.bytes.clear();
        e.bytes.shrink_to_fit();
        e.stale = true;
    }
}

EngResult RendererHost::find(EngAssetKind kind, const char* path, EngAsset* out) {
    if (!path || !*path || !out || kind > ENG_ASSET_KIND_OTHER) return ENG_ERROR_INVALID_ARGUMENT;
    // Meshes and materials are named by the engine's own ids, never found.
    if (kind == ENG_ASSET_KIND_MESH || kind == ENG_ASSET_KIND_MATERIAL) return ENG_ERROR_NOT_FOUND;
    const std::filesystem::path p = std::filesystem::path(path).lexically_normal();
    const std::string key = std::to_string(kind) + ":" + p.generic_string();
    if (auto it = m_byPath.find(key); it != m_byPath.end()) {
        *out = it->second;
        return ENG_OK;
    }
    if (!content::mount().exists(p)) return ENG_ERROR_NOT_FOUND;
    if (m_found.size() >= ENG_ASSET_ID_MASK) return ENG_ERROR_OUT_OF_MEMORY;
    m_found.push_back(p);
    const EngAsset a = ENG_ASSET(kind, uint32_t(m_found.size()));
    m_byPath.emplace(key, a);
    *out = a;
    return ENG_OK;
}

void RendererHost::reloaded(EngAsset a) {
    if (auto it = m_entries.find(a); it != m_entries.end()) it->second.stale = true;
    if (std::find(m_reloaded.begin(), m_reloaded.end(), a) == m_reloaded.end()) m_reloaded.push_back(a);
}

void RendererHost::fileChanged(const std::filesystem::path& p) {
    const std::string changed = p.lexically_normal().generic_string();
    // order-free: which of a file's assets the renderer reloads first; nothing simulated reads it.
    for (auto& [a, e] : m_entries)
        if (e.path.lexically_normal().generic_string() == changed) reloaded(a);
}

const std::vector<EngAsset>& RendererHost::take() {
    m_taken.swap(m_reloaded);
    m_reloaded.clear();
    return m_taken;
}

void RendererHost::untake() {
    for (EngAsset a : m_taken)
        if (std::find(m_reloaded.begin(), m_reloaded.end(), a) == m_reloaded.end()) m_reloaded.push_back(a);
    m_taken.clear();
}

int RendererHost::held() const {
    int n = 0;
    // order-free: a count.
    for (const auto& [a, e] : m_entries) n += int(e.holds);
    return n;
}
