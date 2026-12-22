#pragma once
#include "core/json_read.h"
#include "components/transform_hierarchy.h"
#include "scene/entity_serializer.h"
#include "assets/prefab.h"
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#include <unordered_map>
#include <nlohmann/json.hpp>
#include <set>
#include <map>
#include <flecs.h>

#include "core/transform.h"
#include "components/name.h"
#include "components/made.h"
#include "components/camera.h"
#include "components/rigid_body.h"
#include "components/script_component.h"
#include "components/mesh_renderer.h"
#include "components/entity_id.h"
#include "render/asset_registry.h"
#include "render/texture_registry.h"
#include "render/material_registry.h"
#include "assets/asset_storage.h"
#include "scene/scene_assets.h"
#include "animation/clip_library.h"
#include "render/primitive_library.h"
#include "components/entity_id_util.h"
#include "core/logger.h"
#include <assetlib/asset_registry.h>
#include <assetlib/scene_asset.h>
#include "assets/cookers/scene/scene_cooker.h"

// SceneSerializer is now a thin orchestration layer over EntitySerde: it owns
// which entities are persisted and the async asset plumbing, while all
// component (de)serialization goes through the one shared table.
namespace SceneSerializer {

using EntitySerde::SerdeContext;
using EntitySerde::SerdeMode;
using EntitySerde::IdPolicy;
using EntitySerde::PendingMesh;

// Restore ChildOf links by stable id, after all entities exist. Cycle-guarded.
// Reading an entity id out of untrusted JSON. `je.value("id", 0ull)` does NOT
// fall back to the default when the key exists with the wrong type — it THROWS
// — and this pass runs OUTSIDE the try/catch in loadAsync, which covers only
// json::parse. So `"id": "abc"` in a hand-edited .scene propagated out of scene
// load: the editor died on File->Open, engine_host died on boot. Pinned by
// tests/scene_parents_test.cpp.
inline uint64_t readEntityId(const nlohmann::json& je, const char* key) {
    if (!je.is_object() || !je.contains(key)) return 0;
    const auto& v = je[key];
    // Any NON-NEGATIVE integer. Deliberately not `is_number_unsigned()` alone:
    // nlohmann stores a positive literal built in-process from an `int` as
    // SIGNED, so that check rejected perfectly valid ids depending only on how
    // the json was constructed. A negative or fractional id is still refused —
    // it is not an id, and converting one silently would alias a real entity.
    if (v.is_number_unsigned()) return v.get<uint64_t>();
    if (v.is_number_integer()) {
        const int64_t sv = v.get<int64_t>();
        return sv >= 0 ? (uint64_t)sv : 0;
    }
    return 0;
}

inline void restoreParents(flecs::world& w, const nlohmann::json& scene) {
    if (!scene.is_object() || !scene.contains("entities")) return;
    const auto& entities = scene["entities"];
    if (!entities.is_array()) return;

    std::unordered_map<uint64_t, flecs::entity> byId;
    w.query_builder<const EntityId>().build()
        .each([&](flecs::entity e, const EntityId& id) { byId[id.value] = e; });
    for (const auto& je : entities) {
        // One malformed record costs ONE link, never the rest of the
        // hierarchy: a scene that opens with everything silently unparented is
        // worse than one that reports a problem.
        uint64_t cid = readEntityId(je, "id");
        uint64_t pid = readEntityId(je, "parentId");
        if (!cid || !pid) continue;
        auto ci = byId.find(cid);
        auto pi = byId.find(pid);
        if (ci == byId.end() || pi == byId.end()) continue;
        // safeReparent guards cycles AND over-deep chains (flecs aborts past
        // FLECS_DAG_DEPTH_MAX) — a malformed scene can't crash the engine.
        safeReparent(ci->second, pi->second);
    }
}

// ── Disk save ────────────────────────────────────────────────────────────────
// How entities are written to disk: meshes as asset references, materials by
// name, cooked paths when the asset database knows them. A scene's save and a
// prefab's (editor) both write through it.
inline SerdeContext diskSaveContext(AssetRegistry& assets, assetlib::AssetRegistry* assetLib,
                                    const std::filesystem::path& projectRoot,
                                    const SceneAssets* sceneAssets) {
    SerdeContext ctx;
    ctx.mode        = SerdeMode::Disk;
    // The record, not getMesh: a headless host's meshes have no GPU buffers,
    // and their paths are saved all the same (BUG-0266).
    ctx.meshLookup  = [&assets](MeshHandle h) -> const Mesh* { return assets.meshRecord(h); };
    ctx.projectRoot = projectRoot;
    ctx.assetLib    = assetLib;

    // Handle -> authored material name, so a saved scene carries a reference
    // that survives the process. Without this the old code wrote a slot index.
    // The host passes the lookup in: this used to test a field of the context
    // built three lines up, which nothing had set, so a material override was
    // never saved and reopened as the default (BUG-0072).
    if (sceneAssets && sceneAssets->materialName)
        ctx.materialNameLookup = sceneAssets->materialName;

    // When the assetlib DB is available, resolve source paths → cooked paths
    // so runtime loading can skip Assimp and load straight from cooked binaries.
    if (assetLib && !projectRoot.empty()) {
        ctx.cookedPathLookup = [assetLib, projectRoot](const std::string& sourcePath)
                -> std::string {
            // Primitives don't have cooked counterparts
            if (sourcePath.rfind("engine://", 0) == 0) return {};
            // Compute project-relative path for the DB lookup
            std::error_code ec;
            auto rel = std::filesystem::relative(sourcePath, projectRoot, ec);
            if (ec || rel.empty()) return {};
            auto rec = assetLib->findBySourcePath(rel.generic_string());
            if (rec && rec->state == assetlib::AssetState::Ready
                    && !rec->cookedPath.empty())
                return rec->cookedPath;
            return {};
        };
    }
    return ctx;
}

// The layout of a saved scene file, its "version" (WO-142). Component data
// has revisions of its own ("$rev", per component); this is the file's:
//   1  entities in flecs's table order, floats widened to double
//      (0.11999999731779099 for 0.12f)
//   2  entities sorted by id, each after its parent; every float the shortest
//      decimal that reads back to the same bits (jsonread::savedFloat)
// Both load, to the same values. A newer one loads as far as this engine can
// read it, said once (its unknown components are kept, DR-0034).
inline constexpr int kFileVersion = 2;
inline void checkFileVersion(const nlohmann::json& scene, const std::string& what) {
    const auto v = scene.find("version");
    if (v != scene.end() && v->is_number_integer() && v->get<int64_t>() > kFileVersion)
        LOG_WARN("Scene", "%s is layout version %lld, and this engine knows up to %d: read as far as it can",
                 what.c_str(), (long long)v->get<int64_t>(), kFileVersion);
}

// ── Canonical order (WO-142) ─────────────────────────────────────────────────
// Entities in a saved file sorted by id, each after its parent: the smallest
// id whose parent is written (or not in the file) comes next. flecs's table
// order made a component added to one entity move it, a diff that was not an
// edit. An entity with no id keeps its place among the ones before it.
inline void canonicalOrder(nlohmann::json& entities) {
    if (!entities.is_array() || entities.size() < 2) return;
    auto idOf = [](const nlohmann::json& e, const char* k) -> uint64_t {
        const auto it = e.find(k);
        return it != e.end() && it->is_number_unsigned() ? it->get<uint64_t>() : 0;
    };
    std::map<uint64_t, std::vector<size_t>> byParent;   // parent id -> its children, by index
    std::unordered_map<uint64_t, size_t> index;
    for (size_t i = 0; i < entities.size(); ++i)
        if (const uint64_t id = idOf(entities[i], "id")) index.emplace(id, i);
    std::set<std::pair<uint64_t, size_t>> ready;       // (id, index), smallest first
    for (size_t i = 0; i < entities.size(); ++i) {
        const uint64_t parent = idOf(entities[i], "parentId");
        if (parent && index.count(parent) && parent != idOf(entities[i], "id")) byParent[parent].push_back(i);
        else ready.emplace(idOf(entities[i], "id"), i);
    }
    nlohmann::json out = nlohmann::json::array();
    std::vector<bool> placed(entities.size(), false);
    while (!ready.empty()) {
        const auto [id, i] = *ready.begin();
        ready.erase(ready.begin());
        placed[i] = true;
        out.push_back(std::move(entities[i]));
        if (const auto c = byParent.find(id); id && c != byParent.end())
            for (size_t k : c->second) ready.emplace(idOf(entities[k], "id"), k);
    }
    for (size_t i = 0; i < entities.size(); ++i)   // a cycle of parents: kept, after the rest, as found
        if (!placed[i]) out.push_back(std::move(entities[i]));
    entities = std::move(out);
}

inline bool save(const std::filesystem::path& path,
                 flecs::world& ecs, AssetRegistry& assets,
                 assetlib::AssetRegistry* assetLib = nullptr,
                 const std::filesystem::path& projectRoot = {},
                 const SceneAssets* sceneAssets = nullptr) {
    std::filesystem::create_directories(path.parent_path());
    assignMissingIds(ecs);                              // before the query: set<> is illegal mid-iteration
    const SerdeContext ctx = diskSaveContext(assets, assetLib, projectRoot, sceneAssets);

    nlohmann::json scene;
    scene["version"]  = kFileVersion;
    scene["entities"] = nlohmann::json::array();
    ecs.query_builder<const Name, const Transform>().build()
        .each([&](flecs::entity e, const Name&, const Transform&) {
            if (isMade(e)) return;                      // made by code each load: not saved (made.h)
            scene["entities"].push_back(EntitySerde::saveEntity(e, ctx));
        });

    // Each prefab instance as one entry: its file and what its copy changed.
    if (!projectRoot.empty()) {
        prefab::FileLoader prefabs(projectRoot);
        prefab::collapse(scene, prefabs.loader());
        prefab::stampFiles(scene, projectRoot);   // each file by its uuid too (WO-144)
    }
    canonicalOrder(scene["entities"]);

    std::ofstream f(path, std::ios::binary);   // the same bytes on Windows: no \r\n
    f << jsonread::dumpSaved(scene, 2, path.string());
    LOG_SUCCESS("Scene", "Saved %zu entities → %s",
                scene["entities"].size(), path.filename().string().c_str());
    return f.good();
}

// ── Disk load (async asset streaming) ────────────────────────────────────────
// With a SceneAssets whose loadCookedMesh is set, entities with a cookedPath in
// the scene file load directly from cooked binaries (fast runtime path).
// Entities without one fall through to the legacy import (glTF / Assimp); the
// ones that need a worker thread go through sceneAssets.streamMesh.
inline std::vector<flecs::entity> loadEntities(const nlohmann::json& scene, flecs::world& ecs, AssetStorage& storage,
                                               const SceneAssets& sceneAssets, PrimitiveLibrary* primitives,
                                               const std::filesystem::path& projectRoot,
                                               assetlib::AssetRegistry* assetLib, ClipLibrary* clipLib);

inline bool loadAsync(const std::filesystem::path& scenePath,
                      flecs::world&     ecs,
                      AssetStorage&     storage,
                      const SceneAssets& sceneAssets,
                      PrimitiveLibrary* primitives = nullptr,
                      const std::filesystem::path& projectRoot = {},
                      assetlib::AssetRegistry*     assetLib = nullptr,
                      ClipLibrary*                 clipLib = nullptr) {
    if (std::error_code ec; !std::filesystem::exists(scenePath, ec)) {   // a loop or a long name: not found, not a throw
        LOG_WARN("Scene", "Not found: %s", scenePath.string().c_str());
        return false;
    }
    nlohmann::json scene;
    try {
        std::ifstream f(scenePath);
        scene = jsonread::parseBounded(f);
    } catch (const std::exception& e) {
        LOG_ERROR("Scene", "Parse error: %s", e.what());
        return false;
    }
    checkFileVersion(scene, scenePath.filename().string());
    // Prefab instances become their entities (assets/prefab.h).
    if (!projectRoot.empty()) {
        prefab::resolveFiles(scene, projectRoot);   // a prefab moved with its sidecar (WO-144)
        prefab::FileLoader prefabs(projectRoot);
        prefab::expand(scene, prefabs.loader());
    }
    const std::vector<flecs::entity> made =
        loadEntities(scene, ecs, storage, sceneAssets, primitives, projectRoot, assetLib, clipLib);
    LOG_INFO("Scene", "Loaded scene → %s (%zu entities)", scenePath.filename().string().c_str(), made.size());
    EntitySerde::reportKept(ecs, scenePath.filename().string().c_str());
    return true;
}

// A scene's entities (already expanded) into the world, meshes streaming in:
// a whole scene, or a prefab being placed. The entities made, in file order.
inline std::vector<flecs::entity> loadEntities(const nlohmann::json& scene,
                                               flecs::world&     ecs,
                                               AssetStorage&     storage,
                                               const SceneAssets& sceneAssets,
                                               PrimitiveLibrary* primitives,
                                               const std::filesystem::path& projectRoot,
                                               assetlib::AssetRegistry*     assetLib,
                                               ClipLibrary*                 clipLib) {
    std::vector<flecs::entity> made;
    std::vector<PendingMesh> pending;
    SerdeContext ctx;
    ctx.mode         = SerdeMode::Disk;
    // The host's hooks, with clip binding from the library this load was given
    // when the host supplied none (a cooked skinned mesh binds its standalone
    // clip at the end of its entity, entity_serializer.h's finishSkin).
    SceneAssets assetsHere = sceneAssets;
    if (!assetsHere.bindClip)
        assetsHere.bindClip = clipBinder(clipLib, storage.skeletons, storage.clips);
    ctx.sceneAssets  = &assetsHere;
    ctx.storage      = &storage;
    ctx.primitives   = primitives;
    ctx.pendingAsync = &pending;
    ctx.projectRoot  = projectRoot;
    ctx.assetLib     = assetLib;

    // ONE query for the id index, then O(1) collision checks. Without this,
    // createEntity falls back to findById per entity and the load is quadratic.
    EntityIdIndex ids;
    ids.build(ecs);
    ctx.idIndex = &ids;
    // Entity-reference fields name entities that may come later in the file.
    std::vector<SerdeContext::EntityRef> refs;
    ctx.entityRefs = &refs;

    if (const auto it = scene.find("entities"); it != scene.end() && it->is_array())
        for (const auto& je : *it)
            made.push_back(EntitySerde::createEntity(ecs, je, ctx, IdPolicy::Preserve));
    EntitySerde::resolveEntityRefs(ecs, ctx);

    // Stream deferred (Assimp) meshes on worker threads; wire the handle in
    // on completion. Immediate cases (primitive, glTF, cooked) were resolved
    // in-load — only truly unresolved meshes end up here.
    for (auto& pm : pending) {
        const Name* n = pm.entity.try_get<Name>();
        std::string label = n ? n->value : std::string{};
        flecs::world*     pw       = &ecs;
        flecs::entity_t   eid      = pm.entity.id();
        SkeletonRegistry* skels    = storage.skeletons;   // runtime-owned, outlive the load
        AnimClipRegistry* clipsReg = storage.clips;
        const MaterialHandle mat   = pm.material;
        if (!sceneAssets.streamMesh) {
            // A host that cannot stream (a tool with no loader): say so, and
            // keep the reference so a save still writes it.
            if (UnresolvedMesh* u = pm.entity.try_get_mut<UnresolvedMesh>()) {
                u->reason = "no loader"; u->pending = false;
            }
            LOG_WARN("Scene", "no mesh streaming in this host: %s", pm.assetPath.c_str());
            continue;
        }
        sceneAssets.streamMesh(pm.assetPath, label,
            [pw, eid, skels, clipsReg, clipLib, mat](const StreamedMesh& r) {
                flecs::entity e = pw->entity(eid);
                if (e.id() == 0 || !e.is_alive()) return;
                if (!r.mesh.valid()) {
                    // Failed (not cooked in a build with no cooker, or the
                    // cook failed). The reference stays in UnresolvedMesh, so
                    // a save still writes it (WO-029), and the placeholder
                    // stays on screen (WO-018).
                    if (UnresolvedMesh* u = e.try_get_mut<UnresolvedMesh>()) {
                        LOG_WARN("Scene", "mesh not loaded: %s — reference kept (%s)",
                                 unresolved_mesh::describe(*u).c_str(), r.error.c_str());
                        u->reason = r.error.empty() ? "load failed" : r.error;
                        u->pending = false;
                    }
                    return;
                }
                e.set<MeshRenderer>({r.mesh, mat});
                e.remove<UnresolvedMesh>();
                e.remove<MeshPlaceholder>();
                // The skin: the same wiring the cooked path uses (WO-091).
                EntitySerde::wireSkin(e, r.skeleton, r.clips,
                                      clipBinder(clipLib, skels, clipsReg));
            });
    }

    restoreParents(ecs, scene);
    return made;
}

// ── In-memory snapshot (editor world -> JSON string) ─────────────────────────
inline std::string saveToString(flecs::world& ecs, AssetStorage& assets) {
    assignMissingIds(ecs);
    SerdeContext ctx;
    ctx.mode       = SerdeMode::Memory;
    ctx.meshLookup = [&assets](MeshHandle h) -> const Mesh* { return assets.meshes.getMesh(h); };

    nlohmann::json scene;
    scene["version"]  = kFileVersion;
    scene["entities"] = nlohmann::json::array();
    ecs.query_builder<const Name, const Transform>().build()
        .each([&](flecs::entity e, const Name&, const Transform&) {
            if (isMade(e)) return;                      // its code makes it again in the game's world
            scene["entities"].push_back(EntitySerde::saveEntity(e, ctx));
        });
    return jsonread::dumpSaved(scene, -1, "the Play snapshot");
}

// ── Instant game-world population from snapshot (live handle reuse) ──────────
inline void loadIntoWorld(const std::string& snapshot, flecs::world& world,
                          AssetStorage& /*assets*/) {
    nlohmann::json scene;
    try { scene = jsonread::parseBounded(snapshot); }
    catch (const std::exception& ex) {
        LOG_ERROR("Scene", "loadIntoWorld parse error: %s", ex.what());
        return;
    }
    SerdeContext ctx;
    ctx.mode = SerdeMode::Memory;                       // reuse live handle ids directly

    EntityIdIndex ids;                                  // see the disk path
    ids.build(world);
    ctx.idIndex = &ids;
    std::vector<SerdeContext::EntityRef> refs;          // see the disk path
    ctx.entityRefs = &refs;

    int count = 0;
    for (const auto& je : scene.value("entities", nlohmann::json::array())) {
        EntitySerde::createEntity(world, je, ctx, IdPolicy::Preserve);
        ++count;
    }
    EntitySerde::resolveEntityRefs(world, ctx);
    restoreParents(world, scene);
    LOG_INFO("Scene", "Game world populated: %d entities (instant, shared handles)", count);
}

// ── Cook: JSON scene → binary scene ─────────────────────────────────────────
// Delegates to cookSceneFile() in cookers/scene_cooker.cpp. This thin wrapper
// keeps the same call-site API; the real logic lives in a standalone translation
// unit with minimal includes (so CookService can use it without pulling in flecs,
// entity_serializer, etc.).
inline bool cookScene(const std::filesystem::path& jsonPath,
                      const std::filesystem::path& outPath,
                      assetlib::AssetRegistry* assetLib = nullptr,
                      const std::filesystem::path& projectRoot = {}) {
    // Packed, by this layer's schemas (WO-092): the fastest form to load.
    static const cooked_scene::Packer packer = EntitySerde::scenePacker();
    return cookSceneFile(jsonPath, outPath, assetLib, projectRoot, &packer);
}

} // namespace SceneSerializer
