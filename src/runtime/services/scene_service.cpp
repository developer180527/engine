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
#include "components/sim_random.h"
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
#include "assets/prefab.h"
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
    dropTemplates();   // the edited world's, if any: a template is its world's
    m_outer.active = true;
    m_outer.world = m_world;
    m_outer.scenes.swap(m_scenes);
    m_outer.nextHandle = m_nextHandle;
    m_world = &world;
    // Counted from the session's seed, not on from what the editor has loaded:
    // a replay in another process gives the numbers the take's game saw.
    if (const SimRandom* r = world.try_get<SimRandom>())
        m_nextHandle = (uint32_t)(SimRandom::derive(r->seed, "scenes") >> 34) | 1u;
}

void SceneService::leaveWorld() {
    if (!m_outer.active) return;
    // Its entities die with the world: only the assets the scenes took.
    // order-free: every one is released; the order reaches only mesh handles, which belong to the session.
    for (auto& [h, loaded] : m_scenes)
        for (MeshHandle mesh : loaded.meshHandles) m_assets.unloadMesh(mesh);
    m_scenes.clear();
    dropTemplates();
    m_world = m_outer.world;
    m_scenes.swap(m_outer.scenes);
    m_nextHandle = m_outer.nextHandle;
    m_outer = {};
}

// ═══════════════════════════════════════════════════════════════════════════
// Templates (WO-110)
// ═══════════════════════════════════════════════════════════════════════════

struct SceneService::Template {
    // The template expanded once, as an instance with a stand-in id, and
    // packed as a cooked scene is: a spawn reads it with no JSON (a spawn
    // that expanded the JSON tree per copy cost a tree per bullet).
    std::vector<uint8_t> packed;
    std::vector<uint64_t> sources;   // per packed entity: the template entity it copies
    packed::View view;               // opened once over `packed`, rewound per spawn
    bool reading = false;            // a spawn of it is reading `view` (one inside it opens its own)
    // The schema match, kept while the registry (add-only) and world are these.
    EntitySerde::PackedSchemas match;
    const void* matchRegistry = nullptr;
    size_t matchSchemas = 0;
    const void* matchWorld = nullptr;
    std::string name;      // as the game named it: the copies' PrefabLink
    struct Mesh {
        MeshHandle mesh;
        std::vector<MeshHandle> lods;
        StreamedMesh skin;
    };
    std::unordered_map<std::string, Mesh> meshes;   // each loaded once, for every copy
};

void SceneService::dropTemplates() {
    // order-free: as leaveWorld, here and in the walk inside.
    for (auto& [path, t] : m_templates)
        // order-free: see above.
        for (auto& [name, m] : t->meshes) {
            if (m.mesh.valid()) m_assets.unloadMesh(m.mesh);
            for (MeshHandle h : m.lods) m_assets.unloadMesh(h);
        }
    m_templates.clear();
}

// The template at `absPath`, expanded and packed once; null with `why`.
static bool makeTemplate(const std::string& absPath, const char* name, const EntitySerde::SerdeContext& ctx,
                         std::vector<uint8_t>& packedOut, std::vector<uint64_t>& sources, std::string& why) {
    assetlib::SceneAsset file;
    nlohmann::json tree;
    std::string err;
    if (!assetlib::loadScene(file, absPath, &err) || !cooked_scene::decode(file, tree, err) ||
        !prefab::entitiesOf(tree, &err)) {
        why = std::string("'") + name + "' is not a cooked template: " + err;
        return false;
    }
    // Expanded as a scene's instances are (overrides none, nested files
    // none), under a stand-in instance id each spawn replaces.
    const nlohmann::json entry = {{"id", prefab::freshId()}, {"prefab", {{"path", name}}}};
    nlohmann::json scene = {{"entities", nlohmann::json::array()}};
    const nlohmann::json* t = &tree;
    if (!prefab::expandOne(entry, [t](const std::string&) { return t; }, scene["entities"]) ||
        scene["entities"].empty()) {
        why = std::string("'") + name + "' did not expand (see the log)";
        return false;
    }
    for (const nlohmann::json& je : scene["entities"]) {
        const auto part = je.find(prefab::kPart);
        sources.push_back(part != je.end() ? jsonread::readU64(*part, "source", 0) : 0);
    }
    assetlib::SceneAsset packedScene;
    if (!EntitySerde::packScene(scene, packedScene, err, EntitySerde::schemasOf(ctx))) {
        why = std::string("'") + name + "' cannot be packed: " + err;
        return false;
    }
    packedOut = std::move(packedScene.payload);
    return true;
}

uint64_t SceneService::spawnPrefab(const char* cookedPath, std::string& why) {
    if (!cookedPath || !*cookedPath) { why = "no path"; return 0; }
    if (!m_world) { why = "no world"; return 0; }

    EntitySerde::SerdeContext ctx;
    ctx.mode        = EntitySerde::SerdeMode::Disk;
    ctx.primitives  = m_primitives;

    const std::string absPath = resolvePath(cookedPath);
    std::shared_ptr<Template>& slot = m_templates[absPath];
    if (!slot) {
        auto t = std::make_shared<Template>();
        if (!makeTemplate(absPath, cookedPath, ctx, t->packed, t->sources, why)) {
            m_templates.erase(absPath);
            return 0;
        }
        if (!t->view.open(t->packed.data(), t->packed.size(), why)) {
            m_templates.erase(absPath);
            return 0;
        }
        t->name = cookedPath;
        slot = std::move(t);
    }
    std::shared_ptr<Template> tp = slot;   // a mesh load cannot drop it under us

    SceneAssets hooks;
    hooks.loadCookedMesh = [this, tp, &hooks](const char* path, std::vector<MeshHandle>* lods, StreamedMesh* skin) {
        auto [it, fresh] = tp->meshes.try_emplace(path);
        Template::Mesh& m = it->second;
        if (fresh) {
            AssetService::MeshLods l;
            AssetService::MeshSkin s;
            m.mesh = m_assets.loadMesh(path, &s, &l);
            m.lods = l.levels;
            m.skin.mesh = m.mesh;
            m.skin.skeleton = s.skeleton;
            m.skin.clips = s.clips;
        } else if (!m.mesh.valid()) {
            hooks.failureSaid = true;   // said at the first copy, not at every one
        }
        if (lods) *lods = m.lods;
        if (skin) *skin = m.skin;
        return m.mesh;
    };
    hooks.loadMaterial = [this](const char* name) { return m_assets.loadMaterialAsset(name); };
    hooks.bindClip = clipBinder(m_clipLibrary, m_skeletons, m_clips);
    ctx.sceneAssets = &hooks;
    // The copy's own ids only: indexing the whole world to look for a clash
    // would make every spawn cost the world. They are the template's stand-in
    // ids while it is read, and the copy's fresh ones after.
    EntityIdIndex ids;
    ctx.idIndex = &ids;
    std::vector<EntitySerde::SerdeContext::EntityRef> refs;
    ctx.entityRefs = &refs;

    // A spawn from a script or a kit system comes inside its scope's deferral,
    // and loading an entity sets a component and reads it back (an unknown
    // component kept, an unresolved mesh's reason, a skin to wire): queued,
    // the read finds nothing and flecs aborts. So the copy is made with the
    // deferral suspended, as the C API's component registration is. Its caller
    // refuses a spawn inside a query's iteration (engSpawnPrefab), where a
    // table is locked and nothing structural may happen at once.
    struct Undeferred {
        flecs::world_t* w; bool was;
        explicit Undeferred(flecs::world_t* x) : w(x), was(ecs_is_deferred(x)) { if (was) ecs_defer_suspend(w); }
        ~Undeferred() { if (was) ecs_defer_resume(w); }
    } undeferred(m_world->c_ptr());

    flecs::world& world = *m_world;
    const EntitySerde::SchemaRegistry& registry = EntitySerde::schemasOf(ctx);
    if (tp->matchRegistry != &registry || tp->matchSchemas != registry.all().size() ||
        tp->matchWorld != world.c_ptr()) {
        tp->match = EntitySerde::matchPackedSchemas(tp->view, registry);
        EntitySerde::withComponentIds(tp->match, world);
        tp->matchRegistry = &registry;
        tp->matchSchemas = registry.all().size();
        tp->matchWorld = world.c_ptr();
    }
    const EntitySerde::PackedSchemas& match = tp->match;
    // The template's own view, rewound; a spawn of it from inside this one
    // (a kit's observer) reads its own.
    packed::View own;
    packed::View* vp = &tp->view;
    if (tp->reading) {
        own = tp->view;
        vp = &own;
    }
    struct Reading {
        bool& flag; bool was;
        explicit Reading(bool& f) : flag(f), was(f) { flag = true; }
        ~Reading() { flag = was; }
    } reading(tp->reading);
    packed::View& view = *vp;
    view.rewind();

    // Every entity of the copy made first, in its final table, so a reference
    // between them is written as it is read. A reference out of the copy (an
    // entity of the world, by its stable id) is looked up in the world.
    struct Created { flecs::entity entity; uint64_t fileId, parentId; };
    std::vector<Created> created;
    created.reserve(view.entityCount());
    std::unordered_map<uint64_t, flecs::entity> byFileId;
    byFileId.reserve(view.entityCount());
    packed::Entity pe;
    while (view.next(pe)) {
        const flecs::entity e = EntitySerde::newEntityPacked(world, pe, match);
        created.push_back({e, pe.fileId, pe.parentId});
        if (pe.fileId) byFileId.emplace(pe.fileId, e);
    }
    ctx.resolveNow = [&byFileId, &world](uint64_t sid) -> flecs::entity_t {
        if (auto it = byFileId.find(sid); it != byFileId.end()) return it->second.id();
        const flecs::entity out = findById(world, sid);   // the stable-id index: O(1)
        return out.is_alive() ? out.id() : 0;
    };
    bool bad = !view.complete() || created.empty() || created.size() != tp->sources.size();
    // The copy's own ids, as expanding it under a fresh instance id makes
    // them, set as each entity is read (an id set twice is the stable-id
    // index's work twice). References are resolved by the template's ids.
    const uint64_t instance = prefab::freshId();
    if (!bad) {
        view.rewind();
        for (size_t k = 0; !bad && view.next(pe); ++k) {
            pe.wantedId = k == 0 ? instance : prefab::partId(instance, tp->sources[k]);
            flecs::entity e;
            bad = !EntitySerde::createEntityPacked(world, view, pe, match, ctx, EntitySerde::IdPolicy::Preserve, e,
                                                   created[k].entity);
        }
    }
    if (bad) {
        for (const Created& c : created) if (c.entity.is_alive()) c.entity.destruct();
        why = std::string("'") + cookedPath + "' did not read back (see the log)";
        return 0;
    }
    for (size_t i = 1; i < created.size(); ++i)
        if (auto it = byFileId.find(created[i].parentId); it != byFileId.end())
            safeReparent(created[i].entity, it->second);
    EntitySerde::resolveEntityRefs(world, ctx);   // what resolveNow did not know: loaded as none, with a warning

    for (const Created& c : created) {
        const flecs::entity e = c.entity;
        if (PrefabPart* part = e.try_get_mut<PrefabPart>()) {
            part->root = instance;
            e.modified<PrefabPart>();
        }
    }
    return created.front().entity.id();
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
    // order-free: sorted below.
    for (const auto& [h, loaded] : m_scenes) out.push_back(h);
    // total: handles, each once.
    std::sort(out.begin(), out.end());
    return out;
}

uint32_t SceneService::unloadAll() {
    uint32_t n = 0;
    for (uint32_t h : handles()) n += unloadScene(h) ? 1 : 0;
    return n;
}
