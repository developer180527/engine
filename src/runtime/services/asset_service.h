#pragma once

#include "core/handle.h"
// Header-only and deliberately bgfx-free, so including it here does not drag
// the graphics API into every consumer of AssetService.
#include "render/gpu_resource_cache.h"
#include <cstdint>
#include <filesystem>
#include <memory>
#include <unordered_set>

// Forward declarations — keeps include footprint small for consumers.
class AssetRegistry;
class TextureRegistry;
class MaterialRegistry;
class SkeletonRegistry;
class AnimClipRegistry;
namespace assetlib { class AssetRegistry; struct MeshAsset; }

#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <mutex>

// ---------------------------------------------------------------------------
// AssetService — flat, FFI-friendly API for loading and unloading cooked
// assets at runtime. This is the scripting contract: every method uses only
// primitives, const char*, and typed handles so thin per-language wrappers
// (Lua, C#, etc.) can call through without marshaling structs.
//
// Owns no storage — delegates to the three runtime registries (meshes,
// textures, materials) that EngineRuntime owns. The service is infrastructure,
// not a plugin; it's available before any IEnginePlugin attaches.
//
// Sync load*() methods do file I/O + GPU handle creation on the calling
// thread — suitable for small/critical assets or preload phases.
//
// Async load*Async() methods queue the file I/O onto a background worker;
// call drainUploads() on the main thread each frame to finalize GPU handles.
// Scripts poll via query*() to get the handle once ready.
// ---------------------------------------------------------------------------
class AssetService {
public:
    struct Config {
        AssetRegistry&    meshes;
        TextureRegistry&  textures;
        MaterialRegistry& materials;
        assetlib::AssetRegistry* assetLib = nullptr;  // for texture path resolution
        std::filesystem::path    projectRoot;          // root of the game project
        // Optional — enables SKINNED cooked streaming: v3 cooked meshes carry
        // bones + ozz skeleton/clip archives, registered here on load. Null
        // = skinned cooked meshes are rejected (bare tools).
        SkeletonRegistry* skeletons = nullptr;
        AnimClipRegistry* clips     = nullptr;
    };

    // Skinned payload of a loaded cooked mesh — what a spawner needs to wire
    // SkinnedMesh + Animator on the entity (handles are session-local).
    struct MeshSkin {
        SkeletonHandle              skeleton;
        std::vector<AnimClipHandle> clips;
    };

    // Coarser levels of a cooked mesh (v4), already uploaded. Level 0 is the
    // returned MeshHandle itself; these are 1..n, cheapest last. Empty is the
    // normal case — a mesh below the cooker's triangle threshold, a skinned
    // mesh, or content cooked before v4.
    struct MeshLods {
        std::vector<MeshHandle> levels;
    };

    explicit AssetService(Config cfg);
    ~AssetService();   // stops worker thread
    // Stops the worker and waits for it. Its loads read files through the
    // content mount, so EngineRuntime::shutdown stops it before letting the
    // mount go: one in flight read the mount's root as it was cleared (TSan,
    // script_torture, 2026-12-22). Nothing loads asynchronously after it.
    void stopWorker();

    AssetService(const AssetService&)            = delete;
    AssetService& operator=(const AssetService&) = delete;

    // ----- Sync Load -----

    // Load a cooked mesh binary (.cooked), including any embedded materials
    // and their referenced textures. Relative paths are resolved against
    // the project's .cache directory. Skinned v3 meshes (bones + ozz
    // archives) register their skeleton/clips when Config registries are
    // wired; outSkin (optional) receives the handles for component wiring.
    // Returns a valid MeshHandle on success, invalid (id=0) on failure.
    MeshHandle    loadMesh(const char* cookedPath, MeshSkin* outSkin = nullptr,
                           MeshLods* outLods = nullptr);

    // Load a cooked texture binary (.cooked). Relative paths are resolved
    // against the project's .cache directory.
    TextureHandle loadTexture(const char* cookedPath);

    // Load a cooked MATERIAL **by its authored name** ("zombie_sickly").
    //
    // By name, not by cooked path: a cooked file is <uuid>.cooked, and no one
    // should hand-write a uuid to reference their own material. The name is the
    // addressable identity — the same rule shaders follow, and for the same
    // reason (a shipped dist has no registry to map paths to uuids).
    //
    // Repeat calls return the SAME handle: a spawner asking per entity must not
    // allocate a Material per spawn.
    //
    // Invalid handle on failure, having logged why. A material that will not
    // load must NOT silently fall back to the fixed struct — that renders
    // something plausible and hides the problem.
    MaterialHandle loadMaterialAsset(const char* name);

    // The authored NAME a MaterialHandle was loaded under, or "" for a
    // material that did not come from a .cmat (mesh-embedded ones). Saving a
    // scene needs this: a handle is a session-local slot index and means
    // nothing on disk.
    std::string materialNameOf(MaterialHandle h) const;

    // Scan the cooked materials again if their folder changed since the last
    // scan: a material cooked after the index was built (a project's first
    // open, an edit) is found by name from then on. Whether it changed.
    bool refreshMaterialIndex();

    // Every cooked material name available, sorted. For the editor's material
    // picker, and for telling an author what they could have typed.
    std::vector<std::string> materialNames();

    // ----- Async Load -----
    // Queue a cooked asset for background loading. The worker thread parses
    // the file and prepares GPU data; call drainUploads() each frame on the
    // main thread to finalize bgfx handles. Duplicate requests are ignored.

    void loadMeshAsync(const char* cookedPath);
    void loadTextureAsync(const char* cookedPath);

    // ----- Async Query -----
    // Returns the handle (as uint32_t) if the asset has finished loading
    // and been drained, 0 if still pending or failed. Poll from scripts.

    // The cooked .material a material was loaded from, or empty: one made in
    // code, or not this service's (the renderer host, WO-099).
    std::filesystem::path cookedMaterialPath(MaterialHandle h) const;
    // False: what is loaded from now on, now or in the background, keeps no
    // GPU object of the engine's: a mesh its bounds, ranges, materials and
    // file, a texture its size. A renderer behind the contract draws from the
    // bytes, in a device that is not the engine's (WO-099). Set before the
    // first load: the boot does. With no device it never uploads, whatever
    // this says.
    void setUploads(bool on) { m_uploads = on; }
    bool uploads() const { return m_uploads; }
    bool uploading() const;   // uploads() and a device
    uint32_t queryMesh(const char* cookedPath)    const;
    uint32_t queryTexture(const char* cookedPath) const;
    bool     isLoading(const char* cookedPath)    const;
    // True if the last async load of this path FAILED (parse error, missing
    // file, GPU buffer failure). Distinguishes "will never load" from "still
    // loading" — without it a failed asset is indistinguishable from a
    // never-requested one (audit H.6). A new load*Async() clears it (retry).
    bool     loadFailed(const char* cookedPath)   const;
    int      pendingCount()                       const;

    // ----- Drain -----
    // Main thread only — finalize ONE completed async load per call
    // (creates bgfx handles, registers in registries). Returns true if
    // an asset was processed. Call once per frame to keep frame time smooth,
    // or in a loop if you want to flush everything immediately.

    bool drainUploads();

    // ----- Unload -----

    bool unloadMesh(MeshHandle h);
    // Releases one reference for a cache-owned texture; removes directly for
    // one that is not (async/importer). See the definition — a texture can be
    // shared, and this used to destroy it on the first unload.
    bool unloadTexture(TextureHandle h);
    // Releases a material a game was handed: loaded by name or made in code.
    // False for any other, a model's or a UI panel's included: those belong to
    // their owner, and a slot freed under it goes to the next material made,
    // which the owner then frees in its place.
    bool unloadMaterial(MaterialHandle h);
    // Whether unloadMaterial would release h (it is live and a game's).
    bool releasableMaterial(MaterialHandle h) const;
    // A material made in code (engCreateMaterial) on the standard shader: no
    // name, so materialNameOf is "" and unloadMaterial releases it. Invalid,
    // having logged naming `what`, when the registry is full.
    MaterialHandle addStandardMaterial(const float baseColor[4], float roughness, float metallic, const char* what);

    // ----- Query -----

    size_t meshCount()     const;
    size_t textureCount()  const;
    size_t materialCount() const;

    // ----- Late-binding configuration -----
    // Must be called before any async loads (typically from main.cpp at startup).

    void setAssetLib(assetlib::AssetRegistry* lib) { m_assetLib = lib; }

    void setProjectRoot(const std::filesystem::path& root) {
        m_projectRoot = root;
        m_cacheRoot   = root.empty() ? std::filesystem::path{}
                                     : root / ".cache";
    }
    // Where a relative cooked path is looked up (resolvePath).
    const std::filesystem::path& cacheRoot() const { return m_cacheRoot; }

    // Read-only view of the texture dedup cache, for the VRAM census
    // (render/diag/resource_census.h). The census tooling was built in Phase 2
    // and could not be USED, because the cache it reports on was private with no
    // accessor — a diagnostic nothing can reach is not a diagnostic.
    const gpucache::GpuResourceCache<TextureHandle>& textureCache() const {
        return m_texCache;
    }

    // ----- Residency (audit Q6: the loaded-mesh cache grew without bound) --
    // Byte budget for async-loaded cooked meshes. 0 = unbounded (default —
    // the editor keeps everything). Streaming eviction only makes sense
    // with a budget set (players, big worlds).
    void     setResidencyBudget(uint64_t bytes);

    // ── Texture residency ──────────────────────────────────────────────────
    // Byte budget for the cooked-texture dedup cache. 0 = unbounded (default).
    //
    // Deliberately SEPARATE from the mesh budget above, and much simpler: mesh
    // eviction needs an ECS walk to build an in-use set, because a mesh is
    // referenced by components the cache cannot see. A texture is referenced
    // through m_texCache's own refcount, and evictOverBudget NEVER touches a
    // referenced entry — so this needs no scan and no guard, and is O(1) when
    // no budget is set or the cache is under it.
    //
    // Those refcounts only became trustworthy when unloadTexture stopped
    // bypassing them (BUG-0051), which is why this was not wired before: the
    // ctor's note said "eviction needs the reference counts to be complete
    // first", and until that fix they were not.
    void   setTextureBudget(uint64_t bytes);
    uint64_t textureBudget() const;

    // Release unreferenced cooked textures over the budget, least-recently-used
    // first. Returns bytes freed. Safe to call every frame; the runtime calls it
    // on the same ~1 s tick as the mesh sweep.
    //
    // SYNC-PATH TEXTURES ONLY. It evicts from m_texCache, and only loadTexture
    // populates that; the async drain adds to m_textures directly (see
    // AsyncState::loadedTextures). Async textures are therefore unbounded by
    // this budget — the caveat is stated in full on EngineConfig::textureBudgetMB.
    size_t evictTexturesOverBudget();
    uint64_t residentBytes() const;

    // Could a sweep evict anything at all? Cheap: O(cached meshes), no ECS.
    //
    // Call this BEFORE building the `inUse` set. That set costs a full scan of
    // every world — 0.46 ms at 50 000 entities, measured — and evictOverBudget
    // discards it on its first line whenever there is no budget or the cache is
    // already under it. Since the default budget is 0 (unbounded, what the
    // editor and any project without meshBudgetMB gets), the entire scan was
    // pure waste in the common configuration (BUG-0047).
    //
    // Deliberately not folded INTO evictOverBudget: the expensive part is the
    // caller's, so only the caller can skip it. A function cannot decline an
    // argument it has already been handed.
    bool     residencySweepNeeded() const;

    // Evict least-recently-USED loaded meshes until under budget, skipping
    // ids in `inUse` — assets a live MeshRenderer still references must
    // never vanish under the renderer. The runtime calls this periodically
    // with a scan of both worlds; queryMesh()/loadMeshAsync() stamp use.
    // Evicted paths reload transparently on the next loadMeshAsync (the
    // cooked file is still on disk — this frees GPU + registry residency,
    // not the asset). Returns the number of meshes evicted.
    size_t evictOverBudget(const std::unordered_set<uint32_t>& inUse);

private:
    MeshHandle installMesh(const std::string& key, const std::filesystem::path& absPath,
                           const assetlib::MeshAsset& asset, MeshSkin* outSkin, MeshLods* outLods);
    AssetRegistry&    m_meshes;
    TextureRegistry&  m_textures;
    MaterialRegistry& m_materials;
    SkeletonRegistry* m_skeletons = nullptr;   // optional (skinned streaming)
    AnimClipRegistry* m_clips     = nullptr;

    assetlib::AssetRegistry*  m_assetLib;
    std::filesystem::path     m_projectRoot;
    std::filesystem::path     m_cacheRoot;    // m_projectRoot / ".cache"
    uint64_t                  m_residencyBudget = 0;   // bytes; 0 = unbounded

    // Texture identity + refcounts (renderer audit R1). Before this, every
    // load of the same cooked texture uploaded ANOTHER copy to the GPU —
    // loadTextureFromCooked had no dedup whatsoever, and two materials naming
    // the same image paid for it twice. Keyed by cooked path; the cache owns
    // the mapping, TextureRegistry still owns the resource.
    // See docs/plans/renderer-audit-and-plan.md Phase 1.
    gpucache::GpuResourceCache<TextureHandle> m_texCache;

    // Drops any async path -> handle entry naming `h`. Called from both places a
    // texture can actually die, so the map cannot outlive the slot it names.
    void dropAsyncTexture(TextureHandle h);

    // ── Loaded-mesh cache: path -> handle, shared by the SYNC and ASYNC paths
    // It lives here, not inside AsyncState, because it is a resource cache and
    // not an async concern — and because putting it there made it invisible to
    // synchronous loads. AsyncState is created lazily by ensureWorker(), so a
    // scene that loads every mesh synchronously (the cooked fast path) never had
    // a cache at all: each of 50 000 entities created its own vertex+index
    // buffers and bgfx's 4 096-handle pool ran out after 4 089 of them.
    // Textures avoided this because m_texCache above already sat at this level.
    struct MeshResidency {
        MeshHandle h;
        uint64_t   bytes   = 0;
        uint64_t   lastUse = 0;
        // The cooked LOD chain, cached WITH the mesh. A shared mesh must hand
        // its levels to every caller, not just the one that happened to load it
        // first — otherwise exactly one entity per mesh gets a chain and LOD
        // looks inert at scene scale, which is how it presented.
        std::vector<MeshHandle> lods;

        // The texture cache keys this mesh's load ACQUIRED, one entry per
        // acquire — two materials sharing an image push it twice, because each
        // bumped the refcount once.
        //
        // Without this, unloadMesh released nothing: loadMesh acquires a
        // reference for every material texture and unloadMesh only removed the
        // mesh's own buffers, so a scene's textures sat at refs > 0 forever.
        // That is not a leak the old code could notice — but the moment texture
        // eviction was wired it became the reason eviction reclaims nothing on
        // the normal path, since the cache correctly refuses to evict a
        // referenced entry. Recording the keys is what makes the release
        // exact: release what this load took, not what the material happens to
        // point at now.
        std::vector<std::string> textureKeys;

        // ── Outstanding loadMesh calls not yet matched by unloadMesh ────────
        // 1 at the load that created this entry, +1 for every cache HIT THAT
        // RETURNS THIS HANDLE, -1 per unloadMesh. The mesh dies at 0.
        //
        // The exclusion matters: a skinned hit does not return this handle, it
        // falls through to a full load. See loadMesh — that path re-keys this
        // entry to "<path>\n#superseded:<n>" and installs a fresh one, so an
        // entry can outlive its path binding while its old holders drain. Such
        // keys are never found by path; nothing looks them up, and unloadMesh
        // and evictOverBudget both walk entries rather than keys.
        //
        // WHY: this map dedups by path, so N loads of one .cmesh hand N callers
        // the SAME handle. `unloadMesh` used to end in an unconditional
        // `m_meshes.removeMesh(h)`, which destroyed it for all of them on the
        // first call — and AssetRegistry::removeMesh recycles the slot off a
        // free list with no generation counter, so the survivors did not read
        // garbage, they read a live WRONG mesh. That is BUG-0051's exact shape
        // one resource type over (BUG-0052); reachable from Lua as
        // assets.unloadMesh.
        //
        // NOT the same question eviction asks. evictOverBudget decides liveness
        // from an ECS in-use scan, because a mesh is referenced by components
        // the cache cannot see, and every entry here has refs >= 1 by
        // construction — so refcounts could never drive it. This counts
        // load/unload PAIRS and gates destruction only on that path. The two
        // coexist deliberately; see evictOverBudget for the other half.
        uint32_t refs = 1;

        // What a hit that asks for the skin hands back (WO-091). Before this a
        // skin-asking hit could not, so it fell through to a full reload: every
        // static mesh was re-read per entity when a scene load asked for skins
        // (50 000 entities over one mesh read its file 50 000 times), and a
        // skinned one returned the cached handle with NO skin when the
        // registries were wired, so every instance after the first of a shared
        // character was drawn in bind pose. `staticMesh`: the sync load read the
        // header and found no skeleton, so the skin is empty. `skin`: the
        // skeleton and clips that load registered, shared by every holder
        // (registered skeletons and clips are never released by unloadMesh, so
        // sharing them changes no lifetime). Neither known (an async load, an
        // unreadable skeleton blob): the hit falls through as before.
        bool     staticMesh = false;
        MeshSkin skin;
    };
    mutable std::mutex                             m_loadedMtx;
    // `mutable` alongside m_useClock: queryMesh() is const and must still
    // stamp LRU use, or the cache evicts what is being actively read.
    mutable std::unordered_map<std::string, MeshResidency> m_loadedMeshes;
    mutable uint64_t                               m_useClock = 0;   // LRU ticks
    // `mutable` because queryMesh() is const and a query IS a use: not
    // stamping it would make the LRU evict assets that are actively read.

    // Sync helpers
    TextureHandle loadTextureFromCooked(const std::filesystem::path& absPath);
    TextureHandle resolveTexture(const char* texPath,
                                 const std::filesystem::path& sourceDir);

    // name -> cooked path, built once by scanning <cache>/materials. Mirrors
    // ShaderLibrary's index; see loadMaterialAsset for why it is by name.
    void buildMaterialIndex();
    std::unordered_map<std::string, std::filesystem::path> m_materialByName;
    bool m_uploads = true;
    std::unordered_map<std::string, MaterialHandle>        m_materialLoaded;
    // Reverse of m_materialLoaded, so unloadMaterial can drop the name entry
    // for a handle. Kept as a map rather than searched linearly because unload
    // is on the same per-entity path as load.
    std::unordered_map<uint32_t, std::string>             m_materialByHandle;
    // Materials made in code (addStandardMaterial), by handle id.
    std::unordered_set<uint32_t>                          m_materialMadeInCode;
    // Names already reported missing — the error is loud and expensive to
    // build, and the lookup that produces it runs every call by design.
    std::unordered_set<std::string>                       m_materialMissWarned;
    bool m_materialIndexBuilt = false;
    std::filesystem::file_time_type m_materialDirTime{};   // the folder, when last scanned
    size_t m_materialDirFiles = 0;

    // Async internals (pimpl — keeps threading headers out of this header)
    struct AsyncState;
    std::unique_ptr<AsyncState> m_async;

    void        ensureWorker();
    void        workerLoop();
    std::string resolvePath(const char* cookedPath) const;
};
