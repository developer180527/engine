#pragma once

#include "core/handle.h"
#include <cstdint>
#include <filesystem>
#include <memory>
#include <vector>
#include <string>
#include <unordered_map>

// Forward declarations
class AssetService;
class AssetRegistry;
class TextureRegistry;
class MaterialRegistry;
class PrimitiveLibrary;
class ClipLibrary;
class SkeletonRegistry;
class AnimClipRegistry;
namespace flecs { struct world; }

// ═══════════════════════════════════════════════════════════════════════════
// SceneService — runtime scene loading from cooked binary .scene files.
//
// Built on top of AssetService (Phase 1). Reads the binary scene format
// (memcpy entity records + string table), resolves asset references via
// AssetService::loadMesh(), spawns entities into the ECS world.
//
// Supports:
//   - Sync loadScene()   → parse + load assets + spawn entities
//   - unloadScene()      → destroy entities + unload their assets
//   - preloadScene()     → async pre-load all assets, poll isSceneReady()
//
// This is engine infrastructure (like AssetService), not a plugin.
// All methods use primitives/const char* for FFI compatibility.
// ═══════════════════════════════════════════════════════════════════════════
class SceneService {
public:
    struct Config {
        AssetService&     assets;
        AssetRegistry&    meshes;
        TextureRegistry&  textures;
        MaterialRegistry& materials;
        flecs::world&     world;
        PrimitiveLibrary* primitives = nullptr;
        // Optional — enables skinned spawn wiring (SkinnedMesh + Animator)
        // for v3 cooked meshes and v2 cooked scenes: standalone clipPath
        // binding goes through the ClipLibrary (the packaged cooked clip in
        // ship builds, WO-016), embedded clips come from the mesh itself.
        ClipLibrary*      clipLibrary = nullptr;
        SkeletonRegistry* skeletons   = nullptr;
        AnimClipRegistry* clips       = nullptr;
    };

    explicit SceneService(Config cfg);
    ~SceneService();

    SceneService(const SceneService&)            = delete;
    SceneService& operator=(const SceneService&) = delete;

    // ── Sync scene load ──
    // Load a cooked binary scene: read entities, load all referenced meshes/
    // textures via AssetService, spawn entities into the ECS world.
    // Returns a scene handle (>0 on success, 0 on failure).
    // Relative paths resolved against .cache/ directory.
    uint32_t loadScene(const char* cookedPath);

    // ── Unload ──
    // Destroy all entities spawned by this scene and unload their assets.
    // Returns true if the scene was found and unloaded.
    bool unloadScene(uint32_t sceneHandle);

    // ── Async preload ──
    // Parse the scene file and kick off loadMeshAsync/loadTextureAsync for
    // every referenced asset. Does NOT spawn entities yet. Call isSceneReady()
    // to poll, then loadScene() once ready (assets will already be cached).
    void preloadScene(const char* cookedPath);

    // Returns true only when EVERY asset for the given scene is loaded.
    // A scene with a failed asset is never "ready" — poll sceneLoadFailed()
    // to distinguish "still loading" from "will never be ready" and bail.
    bool isSceneReady(const char* cookedPath) const;

    // True if any of the scene's preloaded assets failed to load (the scene
    // will never become ready without a retry). Audit H.6: failed assets
    // used to silently report as ready.
    bool sceneLoadFailed(const char* cookedPath) const;

    // ── Query ──
    uint32_t sceneEntityCount(uint32_t sceneHandle) const;
    bool isLoaded(uint32_t sceneHandle) const { return m_scenes.count(sceneHandle) != 0; }
    uint32_t activeSceneCount() const;

    // ── The simulation's world ──
    // A snapshot simulation (the editor's Play) runs in a world of its own:
    // scenes loaded while it runs go there, not into the edited world. Enter
    // it at the start, with the scenes loaded before set aside; leave it at
    // the end, which releases the assets its scenes took (their entities die
    // with the world) and brings them back. Entering again leaves first.
    void enterWorld(flecs::world& world);
    void leaveWorld();
    // Entities already in the world, made by something else (the snapshot a
    // simulation starts from), taken as a loaded scene: unloading it destroys
    // them. No assets: those are their maker's.
    uint32_t adopt(const std::string& path, std::vector<uint64_t> entityIds);
    // ── Templates (WO-110) ──
    // A copy of a cooked template (a .prefab, cooked to "prefabs/<name>.cooked",
    // relative to the cache root): its entities, the first the root, each with a
    // fresh stable id, and the references between them kept. The copy is the
    // game's, like an entity it makes: no scene owns it, and a scene change
    // leaves it. The template is read once per world and its meshes loaded once
    // for every copy; both are let go when the world is left. The flecs id of
    // the root, or 0 with `why`.
    uint64_t spawnPrefab(const char* cookedPath, std::string& why);
    size_t templateCount() const { return m_templates.size(); }

    // The scenes loaded now, oldest first.
    std::vector<uint32_t> handles() const;
    // Unloads every scene; how many.
    uint32_t unloadAll();

    // ── Configuration ──
    void setCacheRoot(const std::filesystem::path& root) { m_cacheRoot = root; }
    const std::filesystem::path& cacheRoot() const { return m_cacheRoot; }   // resolvePath's

private:
    // A loaded scene tracks which entities and assets it owns for cleanup.
    struct LoadedScene {
        std::string                path;
        std::vector<uint64_t>      entityIds;      // flecs entity_t values
        std::vector<MeshHandle>    meshHandles;     // for unload
        std::vector<TextureHandle> textureHandles;  // TODO: track from mesh loads
        std::vector<MaterialHandle> materialHandles;
    };

    AssetService&     m_assets;
    AssetRegistry&    m_meshes;
    TextureRegistry&  m_textures;
    MaterialRegistry& m_materials;
    flecs::world*     m_world;   // where scenes go: the edited world, or a simulation's
    struct Outer {
        bool active = false;
        flecs::world* world = nullptr;
        std::unordered_map<uint32_t, LoadedScene> scenes;
        uint32_t nextHandle = 1;
    };
    PrimitiveLibrary* m_primitives  = nullptr;
    ClipLibrary*      m_clipLibrary = nullptr;   // optional skinned wiring
    SkeletonRegistry* m_skeletons   = nullptr;
    AnimClipRegistry* m_clips       = nullptr;
    std::filesystem::path m_cacheRoot;

    uint32_t m_nextHandle = 1;
    std::unordered_map<uint32_t, LoadedScene> m_scenes;
    Outer m_outer;   // the edited world and its scenes, while a simulation's is entered

    // Preload tracking
    struct PreloadEntry {
        std::vector<std::string> meshPaths;
    };
    std::unordered_map<std::string, PreloadEntry> m_preloads;

    std::string resolvePath(const char* cookedPath) const;

    struct Template;   // scene_service.cpp
    std::unordered_map<std::string, std::shared_ptr<Template>> m_templates;   // by resolved path
    void dropTemplates();
};
