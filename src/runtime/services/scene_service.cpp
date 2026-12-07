#include "runtime/services/scene_service.h"

#include "runtime/services/asset_service.h"
#include "render/asset_registry.h"
#include "render/texture_registry.h"
#include "render/material_registry.h"
#include "render/primitive_library.h"
#include "core/logger.h"

#include "core/transform.h"
#include "components/transform_hierarchy.h"   // safeReparent (depth/cycle-guarded)
#include "components/entity_id_util.h"
#include "components/name.h"
#include "components/mesh_renderer.h"
#include "components/camera.h"
#include "components/rigid_body.h"
#include "components/script_component.h"
#include "components/character_controller.h"
#include "components/entity_id.h"
#include "components/light.h"
#include "components/skinned_mesh.h"
#include "components/lod_mesh.h"      // cooked LOD chain -> LodMesh
#include "render/world/lod.h"          // kMaxLodLevels
#include "components/animator.h"
#include "animation/clip_library.h"        // standalone clipPath binding
#include "animation/skeleton_registry.h"
#include "animation/clip_registry.h"

#include <assetlib/scene_asset.h>
#include <nlohmann/json.hpp>

#include "core/json_read.h"
#include "assets/cbor_reader.h"
#include "assets/cooked_scene.h"
#include "scene/entity_serializer.h"
#include "scene/scene_assets.h"

#include <flecs.h>
#include <algorithm>
#include <unordered_map>

// ═══════════════════════════════════════════════════════════════════════════
// Construction
// ═══════════════════════════════════════════════════════════════════════════

SceneService::SceneService(Config cfg)
    : m_assets(cfg.assets)
    , m_meshes(cfg.meshes)
    , m_textures(cfg.textures)
    , m_materials(cfg.materials)
    , m_world(&cfg.world)
    , m_primitives(cfg.primitives)
    , m_clipLibrary(cfg.clipLibrary)
    , m_skeletons(cfg.skeletons)
    , m_clips(cfg.clips)
{}

SceneService::~SceneService() = default;

// ═══════════════════════════════════════════════════════════════════════════
// Path helper
// ═══════════════════════════════════════════════════════════════════════════

std::string SceneService::resolvePath(const char* cookedPath) const {
    std::filesystem::path p(cookedPath);
    if (p.is_relative() && !m_cacheRoot.empty())
        p = m_cacheRoot / p;
    std::string s = p.string();
    std::replace(s.begin(), s.end(), '\\', '/');
    return s;
}

// ═══════════════════════════════════════════════════════════════════════════
// Sync loadScene
// ═══════════════════════════════════════════════════════════════════════════

uint32_t SceneService::loadScene(const char* cookedPath) {
    if (!cookedPath || cookedPath[0] == '\0') return 0;
    const std::string absPath = resolvePath(cookedPath);

    // ── The cooked scene is the scene's own saved form (WO-091) ─────────────
    // Read through the schema registry, exactly as the editor reads a .scene, so
    // every component the scene holds reaches the game: colour grading, kits'
    // components, components from a provider this build lacks (kept, DR-0034).
    // This replaced a fixed 256-byte record with slots for nine components.
    assetlib::SceneAsset file;
    std::string why;
    if (!assetlib::loadScene(file, absPath, &why)) {
        LOG_ERROR("SceneService", "Failed to load scene %s: %s", cookedPath, why.c_str());
        return 0;
    }
    LoadedScene loaded;
    loaded.path = absPath;

    // Assets through this service, every mesh handle recorded for unload.
    SceneAssets hooks;
    hooks.loadCookedMesh = [this, &loaded](const char* path, std::vector<MeshHandle>* lods,
                                           StreamedMesh* skin) {
        AssetService::MeshLods l;
        AssetService::MeshSkin s;
        const MeshHandle h = m_assets.loadMesh(path, &s, &l);
        if (h.valid()) loaded.meshHandles.push_back(h);
        for (MeshHandle lh : l.levels) loaded.meshHandles.push_back(lh);
        if (lods) *lods = l.levels;
        if (skin) { skin->mesh = h; skin->skeleton = s.skeleton; skin->clips = s.clips; }
        return h;
    };
    hooks.loadMaterial = [this](const char* name) { return m_assets.loadMaterialAsset(name); };
    hooks.bindClip = clipBinder(m_clipLibrary, m_skeletons, m_clips);

    EntitySerde::SerdeContext ctx;
    ctx.mode        = EntitySerde::SerdeMode::Disk;
    ctx.sceneAssets = &hooks;
    ctx.primitives  = m_primitives;
    // Collision checks through the index, not findById: findById is a full
    // query, and per entity it made a scene load quadratic.
    EntityIdIndex ids;
    ids.build(*m_world);
    ctx.idIndex = &ids;
    std::vector<EntitySerde::SerdeContext::EntityRef> refs;
    ctx.entityRefs = &refs;

    // Pass 1: every entity. Pass 2: parents, by the ids AS WRITTEN (a colliding
    // id is reassigned on load, so the file's ids are what links refer to).
    struct Created { flecs::entity entity; uint64_t fileId, parentId; };
    std::vector<Created> created;

    // ── Read in place, in one pass (WO-092) ─────────────────────────────────
    // The payload is the CBOR the cook writes, read without building a JSON tree
    // (which was most of a load's time). Nothing is validated first: anything
    // that is not what the cook writes (a failed read, a byte outside the subset
    // nlohmann writes, a repeated key, trailing bytes) ends the attempt, and
    // everything it made is undone. The scene is then read through the tree,
    // exactly as before: it refuses what nlohmann refuses and reads the rest by
    // nlohmann's rules. A valid cook never takes that path.
    const uint8_t* data = file.payload.data();
    const std::size_t size = file.payload.size();

    // ── Packed (WO-092): the cook's fastest form ────────────────────────────
    // Registered components copied straight into place by their schemas; the
    // rest read in place as CBOR. A packed file has no tree to fall back to, so
    // one that does not read is refused, with everything it made undone.
    if (file.header.encoding == (uint32_t)assetlib::ScenePayload::Packed) {
        auto undo = [&] {
            for (const Created& c : created) if (c.entity.is_alive()) c.entity.destruct();
            for (MeshHandle h : loaded.meshHandles) m_assets.unloadMesh(h);
        };
        packed::View view;
        if (!view.open(data, size, why)) {
            LOG_ERROR("SceneService", "Failed to load scene %s: %s", cookedPath, why.c_str());
            return 0;
        }
        EntitySerde::PackedSchemas match =
            EntitySerde::matchPackedSchemas(view, EntitySerde::schemasOf(ctx));
        EntitySerde::withComponentIds(match, *m_world);   // entities made in their final table
        created.reserve(view.entityCount());
        packed::Entity pe;
        bool bad = false;
        while (!bad && view.next(pe)) {
            flecs::entity e;
            bad = !EntitySerde::createEntityPacked(*m_world, view, pe, match, ctx,
                                                   EntitySerde::IdPolicy::Preserve, e);
            created.push_back({e, pe.fileId, pe.parentId});
        }
        if (bad || !view.complete()) {
            undo();
            LOG_ERROR("SceneService", "Failed to load scene %s: the packed scene is truncated "
                      "or corrupt (re-cook it)", cookedPath);
            return 0;
        }
    }
    auto inPlace = [&]() -> bool {
        cbor::Reader r(data, size);
        cbor::Item top;
        if (!r.head(top) || top.kind != cbor::Kind::Map) return false;
        bool sawEntities = false;
        for (uint64_t n = 0; n < top.count; ++n) {
            cbor::Item key;
            if (!r.head(key) || key.kind != cbor::Kind::Text) return false;
            if (key.text != "entities") { if (!r.skip()) return false; continue; }
            if (sawEntities) return false;   // repeated: the tree keeps the last
            sawEntities = true;
            cbor::Item arr;
            if (!r.head(arr)) return false;
            if (arr.kind != cbor::Kind::Array) return false;   // the tree refuses it, by name
            created.reserve((std::size_t)arr.count);
            for (uint64_t k = 0; k < arr.count; ++k) {
                const std::size_t at = r.pos();
                cbor::Item head;
                if (!r.head(head)) return false;
                r.seek(at);
                if (head.kind == cbor::Kind::Map) {
                    EntitySerde::CookedIds cid;
                    flecs::entity e;
                    const bool ok = EntitySerde::createEntityCbor(
                        *m_world, data, size, at, ctx, EntitySerde::IdPolicy::Preserve, e, &cid);
                    created.push_back({e, cid.fileId, cid.parentId});
                    if (!ok) return false;
                }
                // Not an entity: skipped, as the editor does.
                if (!r.skip()) return false;
            }
        }
        return sawEntities && !r.failed() && r.pos() == size;
    };
    const bool packedScene = file.header.encoding == (uint32_t)assetlib::ScenePayload::Packed;
    if (!packedScene && !inPlace()) {
        // Undo the attempt: its entities, its mesh references, its pending links.
        for (const Created& c : created) if (c.entity.is_alive()) c.entity.destruct();
        for (MeshHandle h : loaded.meshHandles) m_assets.unloadMesh(h);
        created.clear();
        loaded.meshHandles.clear();
        refs.clear();
        ids.build(*m_world);
        nlohmann::json scene;
        if (!cooked_scene::decode(file, scene, why)) {
            LOG_ERROR("SceneService", "Failed to load scene %s: %s", cookedPath, why.c_str());
            return 0;
        }
        const nlohmann::json& entities = scene["entities"];
        created.reserve(entities.size());
        for (const nlohmann::json& je : entities) {
            if (!je.is_object()) continue;   // not an entity: skipped, as the editor does
            flecs::entity e = EntitySerde::createEntity(*m_world, je, ctx,
                                                        EntitySerde::IdPolicy::Preserve);
            created.push_back({e, jsonread::readU64(je, "id", 0), jsonread::readU64(je, "parentId", 0)});
        }
    }
    for (const Created& c : created) loaded.entityIds.push_back(c.entity.id());
    std::unordered_map<uint64_t, flecs::entity> byFileId;
    byFileId.reserve(created.size());
    for (const Created& c : created)
        if (c.fileId) byFileId.emplace(c.fileId, c.entity);   // first claimant wins
    for (const Created& c : created) {
        if (!c.parentId) continue;
        auto it = byFileId.find(c.parentId);
        if (it == byFileId.end()) continue;
        safeReparent(c.entity, it->second);   // cycle + depth guarded
    }
    EntitySerde::resolveEntityRefs(*m_world, ctx);

    const uint32_t handle = m_nextHandle++;
    const size_t count = loaded.entityIds.size();
    m_scenes[handle] = std::move(loaded);
    LOG_SUCCESS("SceneService", "Loaded scene: %s (%zu entities, handle=%u)",
                cookedPath, count, handle);
    EntitySerde::reportKept(*m_world, cookedPath);
    return handle;
}

// ═══════════════════════════════════════════════════════════════════════════
// Unload
// ═══════════════════════════════════════════════════════════════════════════

bool SceneService::unloadScene(uint32_t sceneHandle) {
    auto it = m_scenes.find(sceneHandle);
    if (it == m_scenes.end()) return false;

    auto& loaded = it->second;

    // Destroy entities (children are auto-destroyed by flecs ChildOf)
    for (auto eid : loaded.entityIds) {
        flecs::entity e = m_world->entity(eid);
        if (e.is_alive())
            e.destruct();
    }

    // Unload owned assets
    for (auto h : loaded.meshHandles)
        m_assets.unloadMesh(h);

    LOG_INFO("SceneService", "Unloaded scene handle=%u (%zu entities, %zu meshes)",
             sceneHandle, loaded.entityIds.size(), loaded.meshHandles.size());

    m_scenes.erase(it);
    return true;
}

// ═══════════════════════════════════════════════════════════════════════════
// Async preload
// ═══════════════════════════════════════════════════════════════════════════

void SceneService::preloadScene(const char* cookedPath) {
    if (!cookedPath || cookedPath[0] == '\0') return;

    std::string absPath = resolvePath(cookedPath);

    // Already preloading?
    if (m_preloads.count(absPath)) return;

    assetlib::SceneAsset file;
    std::string why;
    std::vector<std::string> meshes;
    if (!assetlib::loadScene(file, absPath, &why) || !cooked_scene::meshPathsOf(file, meshes, why)) {
        LOG_ERROR("SceneService", "preloadScene: %s: %s", cookedPath, why.c_str());
        return;
    }

    PreloadEntry entry;
    for (std::string& mesh : meshes) {
        m_assets.loadMeshAsync(mesh.c_str());
        entry.meshPaths.push_back(std::move(mesh));
    }

    m_preloads[absPath] = std::move(entry);
    LOG_INFO("SceneService", "Preloading scene: %s (%zu meshes queued)",
             cookedPath, m_preloads[absPath].meshPaths.size());
}

bool SceneService::isSceneReady(const char* cookedPath) const {
    if (!cookedPath) return false;
    std::string absPath = resolvePath(cookedPath);
    auto it = m_preloads.find(absPath);
    if (it == m_preloads.end()) return false;

    // Ready means EVERY mesh actually has a handle. The old check ("no
    // handle AND still loading") let a FAILED load fall through as ready —
    // no handle, no longer loading, silently missing forever (audit H.6).
    // Callers distinguish "still loading" from "doomed" via
    // sceneLoadFailed().
    for (const auto& path : it->second.meshPaths)
        if (m_assets.queryMesh(path.c_str()) == 0)
            return false;
    return true;
}

bool SceneService::sceneLoadFailed(const char* cookedPath) const {
    if (!cookedPath) return false;
    std::string absPath = resolvePath(cookedPath);
    auto it = m_preloads.find(absPath);
    if (it == m_preloads.end()) return false;

    for (const auto& path : it->second.meshPaths)
        if (m_assets.loadFailed(path.c_str()))
            return true;
    return false;
}

// ═══════════════════════════════════════════════════════════════════════════
// Query
// ═══════════════════════════════════════════════════════════════════════════

uint32_t SceneService::sceneEntityCount(uint32_t sceneHandle) const {
    auto it = m_scenes.find(sceneHandle);
    return it != m_scenes.end()
        ? static_cast<uint32_t>(it->second.entityIds.size()) : 0;
}

uint32_t SceneService::activeSceneCount() const {
    return static_cast<uint32_t>(m_scenes.size());
}

// ═══════════════════════════════════════════════════════════════════════════
// The simulation's world
// ═══════════════════════════════════════════════════════════════════════════

void SceneService::enterWorld(flecs::world& world) {
    if (m_outer.active) leaveWorld();
    m_outer.active = true;
    m_outer.world = m_world;
    m_outer.scenes.swap(m_scenes);
    m_world = &world;
}

void SceneService::leaveWorld() {
    if (!m_outer.active) return;
    // Its entities die with the world: only the assets the scenes took.
    for (auto& [h, loaded] : m_scenes)
        for (MeshHandle mesh : loaded.meshHandles) m_assets.unloadMesh(mesh);
    m_scenes.clear();
    m_world = m_outer.world;
    m_scenes.swap(m_outer.scenes);
    m_outer = {};
}

uint32_t SceneService::adopt(const std::string& path, std::vector<uint64_t> entityIds) {
    LoadedScene loaded;
    loaded.path = path;
    loaded.entityIds = std::move(entityIds);
    const uint32_t handle = m_nextHandle++;
    m_scenes.emplace(handle, std::move(loaded));
    return handle;
}

std::vector<uint32_t> SceneService::handles() const {
    std::vector<uint32_t> out;
    out.reserve(m_scenes.size());
    for (const auto& [h, loaded] : m_scenes) out.push_back(h);
    std::sort(out.begin(), out.end());
    return out;
}

uint32_t SceneService::unloadAll() {
    uint32_t n = 0;
    for (uint32_t h : handles()) n += unloadScene(h) ? 1 : 0;
    return n;
}
