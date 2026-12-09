#include "core/thread_start.h"
#include "runtime/services/asset_service.h"

#include <assetlib/material_asset.h>

#include "render/asset_registry.h"
#include "render/texture_registry.h"
#include "render/material_registry.h"
#include "render/mesh.h"
#include "render/texture.h"
#include "render/material.h"
#include "render/vertex.h"
#include "render/skinned_vertex.h"
#include "animation/cooked_skin.h"        // v3 skinned payload decode
#include "animation/skeleton_registry.h"
#include "animation/clip_registry.h"
#include "core/logger.h"
#include "core/content/content_mount.h"   // every read through the mount (WO-128)

#include <assetlib/mesh_asset.h>
#include <assetlib/texture_asset.h>
#include <assetlib/asset_registry.h>

#include "render/gpu.h"
#include "runtime/services/texture_colour.h"
#include <cstring>
#include <algorithm>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <queue>
#include <set>
#include <unordered_map>
#include <atomic>

// ═══════════════════════════════════════════════════════════════════════════
// Async internals — GPU-ready intermediate types + worker state
// ═══════════════════════════════════════════════════════════════════════════

// Pre-copied texture pixels (staged on a worker thread, handle on main).
// Carries the cooked format + mip count so block-compressed (BC7/BC5)
// payloads upload as-is — the runtime never decodes texels.
struct TexGPU {
    gpu::Blob* mem = nullptr;
    uint16_t w = 0, h = 0;
    uint32_t format = 0;      // assetlib::TextureFormatId
    uint32_t mips   = 1;
    gpu::ColourSpace cs = gpu::ColourSpace::Linear;
};

// The colour-space rule every cooked upload shares — see texture_colour.h.
gpu::ColourSpace cookedColourSpace(const assetlib::TextureHeader& h,
                                   const char* name) {
    if (h.colourSpace == assetlib::kTexColourLegacy) {
        static std::atomic_flag warned = ATOMIC_FLAG_INIT;
        if (!warned.test_and_set())
            LOG_WARN("AssetService", "%s was cooked before textures recorded "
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

// Worker side: stage a cooked texture's payload for main-thread creation.
static TexGPU stageTexGPU(const assetlib::TextureAsset& t) {
    TexGPU out;
    const gpu::ColourSpace cs = cookedColourSpace(t.header, "streamed texture");
    // Format check BEFORE the memcpy: createTexture2D's refusal would strand the
    // staged bytes for the process lifetime (render/gpu.h), and a mis-targeted
    // build takes that path for every texture in the scene.
    if (!gpu::textureFormatSupported(t.header.format, cs)) return out;
    if (!gpu::textureSizeMatches(t.header.width, t.header.height, t.header.mipCount, t.header.format, t.pixels.size())) {
        LOG_ERROR("AssetService", "streamed texture: payload does not match its header (truncated or damaged)");
        return out;
    }
    out.mem    = gpu::copy(t.pixels.data(), (uint32_t)t.pixels.size());
    out.w      = (uint16_t)t.header.width;
    out.h      = (uint16_t)t.header.height;
    out.format = t.header.format;
    out.mips   = t.header.mipCount ? t.header.mipCount : 1;
    out.cs     = cs;
    return out;
}

// Main thread: one create path for every cooked-texture drain site.
static gpu::TextureHandle createTexFromGPU(const TexGPU& t) {
    return gpu::createTexture2D(t.w, t.h, (uint16_t)t.mips, t.format, t.cs, t.mem);
}

// Pre-copied material data ready for main-thread finalization
struct MatGPU {
    float       baseColorFactor[4] = {1,1,1,1};
    float       roughness          = 0.7f;
    float       metallic           = 0.0f;
    TexGPU      baseColor;
    TexGPU      normalMap;
    std::string baseColorName;
    std::string normalMapName;
};

struct SubGPU {
    uint32_t indexOffset    = 0;
    uint32_t indexCount     = 0;
    uint32_t materialIndex  = 0;
};

// Tagged result pushed from worker → main
struct ReadyAsset {
    enum Type { kMesh, kTexture } type;
    std::string key;         // normalized path (cache key)
    bool        success = false;
    std::string error;

    // ── Mesh fields (type == kMesh) ──
    gpu::Blob* vertexMem  = nullptr;
    gpu::Blob* indexMem   = nullptr;
    uint32_t            indexCount  = 0;
    uint32_t            indexStride = 4;
    uint32_t            vertexFlags = 0;   // the cooked vertex format
    float               boundsMin[3]{};
    float               boundsMax[3]{};
    std::string         sourcePath;
    std::vector<MatGPU> materials;
    std::vector<SubGPU> submeshes;

    // ── Texture fields (type == kTexture) ──
    TexGPU texData;
};

struct AssetService::AsyncState {
    engine::threads::Thread worker;
    std::atomic<bool>       running{true};

    // Request queue (main → worker)
    struct Request {
        ReadyAsset::Type type;
        std::string      key;
        std::string      absPath;
    };
    std::mutex              pendingMtx;
    std::condition_variable pendingCV;
    std::queue<Request>     pending;
    std::set<std::string>   inFlight;   // keys currently being processed

    // Result queue (worker → main)
    std::mutex              readyMtx;
    std::queue<ReadyAsset>  ready;

    // Loaded cache — written by main thread in drain, read by query*().
    // Meshes carry residency bookkeeping (bytes + LRU stamp) so
    // evictOverBudget can keep the cache bounded (audit Q6).
    // loadedMeshes / its mutex / the LRU clock moved to AssetService itself —
    // see the note there. A cache that only exists once a worker thread has been
    // spawned is a cache the synchronous path cannot use.
    // Guarded by AssetService::m_loadedMtx, which covers both loaded maps.
    std::unordered_map<std::string, TextureHandle>  loadedTextures;
    // Keys whose load FAILED (parse error, bad file, GPU buffer failure).
    // Without this a failed asset has no handle and is no longer in flight —
    // indistinguishable from "never requested" to pollers like isSceneReady,
    // which then reported scenes containing assets that will never appear
    // (audit H.6). A fresh load*Async() request clears the key (retry).
    std::set<std::string>                           failedKeys;
};

// ═══════════════════════════════════════════════════════════════════════════
// Construction / Destruction
// ═══════════════════════════════════════════════════════════════════════════

AssetService::AssetService(Config cfg)
    : m_meshes(cfg.meshes)
    , m_textures(cfg.textures)
    , m_materials(cfg.materials)
    , m_skeletons(cfg.skeletons)
    , m_clips(cfg.clips)
    , m_assetLib(cfg.assetLib)
    , m_projectRoot(cfg.projectRoot)
    , m_cacheRoot(cfg.projectRoot.empty() ? std::filesystem::path{}
                                          : cfg.projectRoot / ".cache")
    // THE ONE PLACE a cache-owned texture actually dies. Eviction hands the
    // resource back to the registry, whose RAII destroys the GPU texture; the
    // cache never calls the GPU itself, which is what keeps it testable without
    // one. Both the registry slot AND the async path->handle map are released
    // here, together, so no caller can free one without the other — see
    // unloadTexture, which used to free the slot and leave both maps naming it.
    //
    // No budget yet: eviction needs the reference counts to be complete first
    // (only the sync path is wired), and evicting against partial refcounts
    // would drop textures still in use.
    , m_texCache([this](const TextureHandle& h) {
          dropAsyncTexture(h);
          m_textures.removeTexture(h);
      })
{}

AssetService::~AssetService() {
    if (m_async) {
        m_async->running = false;
        m_async->pendingCV.notify_all();
        if (m_async->worker.joinable())
            m_async->worker.join();
        // Undrained staging blobs are freed by the backend at shutdown.
    }
}

// ═══════════════════════════════════════════════════════════════════════════
// Path helpers
// ═══════════════════════════════════════════════════════════════════════════

std::string AssetService::resolvePath(const char* cookedPath) const {
    std::filesystem::path p(cookedPath);
    if (p.is_relative() && !m_cacheRoot.empty())
        p = m_cacheRoot / p;
    std::string s = p.string();
    std::replace(s.begin(), s.end(), '\\', '/');
    return s;
}

// Worker-safe: resolve a texture path and load its cooked pixels.
// Returns TexGPU with staged memory (thread-safe), or empty on miss.
static TexGPU resolveTextureGPU(const char* texPath,
                                 const std::filesystem::path& sourceDir,
                                 assetlib::AssetRegistry* assetLib,
                                 const std::filesystem::path& projectRoot,
                                 const std::filesystem::path& cacheRoot) {
    if (!texPath || texPath[0] == '\0') return {};

    // SIBLING .ctex FIRST. A cooked mesh's embedded textures are written by
    // MeshCooker as extra outputs BESIDE the cooked file, and the material
    // stores only their basename — "the loader resolves that against the
    // cooked file's own directory" (src/assets/info.md). They are not
    // registry assets, so the registry lookup below can never find them.
    //
    // Skipping this step is why shipped builds rendered UNTEXTURED while
    // reporting success: every material's texture resolved to nothing, and
    // "0.0 MB of textures" looked like a BC-compression win instead of a bug.
    {
        std::error_code sec;
        const auto direct = sourceDir / texPath;
        if (content::mount().exists(direct)) {
            assetlib::TextureAsset sibling;
            if (assetlib::loadTexture(sibling, direct))
                return stageTexGPU(sibling);
        }
    }

    // Otherwise it names a SOURCE asset (assets/foo.png) that the registry
    // maps to its own cooked output.
    if (!assetLib || projectRoot.empty()) return {};

    std::filesystem::path absTexPath = sourceDir / texPath;
    std::error_code ec;
    auto relPath = std::filesystem::relative(absTexPath, projectRoot, ec);
    if (ec) return {};

    auto rec = assetLib->findBySourcePath(relPath.generic_string());
    if (!rec || rec->state != assetlib::AssetState::Ready
             || rec->cookedPath.empty())
        return {};

    auto cookedAbs = cacheRoot / rec->cookedPath;
    if (!content::mount().exists(cookedAbs)) return {};

    assetlib::TextureAsset texAsset;
    if (!assetlib::loadTexture(texAsset, cookedAbs)) return {};
    return stageTexGPU(texAsset);
}

// ═══════════════════════════════════════════════════════════════════════════
// Sync loadMesh
// ═══════════════════════════════════════════════════════════════════════════

MeshHandle AssetService::loadMesh(const char* cookedPath, MeshSkin* outSkin,
                                  MeshLods* outLods) {
    if (!cookedPath || cookedPath[0] == '\0') return {};

    // ── Dedup by cooked path, and it is not an optimisation ─────────────────
    // Two entities referencing the same mesh must SHARE one pair of GPU buffers.
    // Without this, sync loadMesh created a new vertex+index buffer per CALL, and
    // the backend's pool is 4096 index buffers: a scene of 50 000
    // entities drawing 176 distinct cooked meshes loaded 4 089 of them and then
    // failed 45 911 times with "GPU buffer creation failed", rendering 8% of the
    // scene. The count is the giveaway — it is the handle pool, not the files.
    //
    // Textures already worked this way ("every load of the same cooked texture
    // uploaded ANOTHER copy to the GPU", renderer audit R1 -> m_texCache). Meshes
    // never got the same treatment, and the primitive path hid it: every stress
    // scene to date used engine://primitive/cube, which is one shared mesh and
    // therefore one buffer pair however many entities reference it.
    //
    // Reuses the ASYNC path's map rather than introducing a second one. One cache
    // per resource kind is the point: a sync load and an async load of the same
    // path must not each create buffers. When async is absent (tools, tests) this
    // degrades to the old no-dedup behaviour rather than silently doing nothing.
    const std::string key = cookedPath;
    {
        std::lock_guard<std::mutex> lk(m_loadedMtx);
        auto it = m_loadedMeshes.find(key);
        if (it != m_loadedMeshes.end() && it->second.h.valid()) {
            it->second.lastUse = ++m_useClock;   // keep LRU honest
            // The chain travels with the cache entry. A cache HIT that returned
            // without filling this gave exactly the first entity per mesh an LOD
            // chain and every subsequent one none — 20 000 objects sharing 176
            // meshes would have produced 176 LOD'd entities and looked inert.
            if (outLods) outLods->levels = it->second.lods;
            // A RETURNED HIT IS AN ACQUISITION (BUG-0052): the caller now holds
            // a handle a previous caller also holds, and unloadMesh must not
            // destroy it for both on the first call.
            //
            // Incremented at each `return`, NOT once above, because the skinned
            // fall-through below does not hand back this handle — it drops
            // through to a full load that installs a DIFFERENT one. A count
            // taken before the branch would attach this caller to a handle it
            // never receives. The old entry's own count is not lost; it is
            // carried out of the way with the entry (see below).
            if (outSkin && (it->second.staticMesh || it->second.skin.skeleton.valid())) {
                // The skin is known: empty for a static mesh, the registered
                // skeleton and clips for a skinned one. The cached handle is it.
                *outSkin = it->second.skin;
                ++it->second.refs;
                return it->second.h;
            }
            if (outSkin) {
                // A cached skinned mesh cannot hand back its skeleton/clip
                // handles from here, so fall through to a full load rather than
                // return a mesh whose skin the caller silently never receives.
                if (m_meshes.getMesh(it->second.h) == nullptr
                    || !m_skeletons) {
                    // ── SUPERSEDED, NOT ABANDONED ───────────────────────────
                    // The full load below ends in `m_loadedMeshes[key] = {...}`,
                    // which OVERWRITES this entry. Left alone, that discards two
                    // things this entry is the only record of:
                    //
                    //   - its textureKeys, so the references loadMesh acquired
                    //     for the superseded mesh's materials are never given
                    //     back and the texture budget reclaims nothing;
                    //   - its refs, so if more than one caller holds the old
                    //     handle they each reach `removeMesh` through the
                    //     no-entry path below and destroy it more than once —
                    //     BUG-0052 again, into a slot with no generation counter.
                    //
                    // It used to be universal: every skin-asking hit came here,
                    // static meshes included. Since WO-091 an entry whose skin is
                    // known (static, or a registered skeleton) returns above, so
                    // this is reached only by one whose skin is unknown: an async
                    // load, or a skinned mesh whose skeleton blob did not decode.
                    //
                    // So re-key the entry instead of letting it be overwritten.
                    // unloadMesh matches entries by HANDLE, not by key, so the
                    // old holders still find it, still decrement, and the last
                    // of them still releases its textures and its registry slot.
                    // Eviction likewise walks the whole map and gates on the ECS
                    // in-use scan, so a superseded entry is reclaimable exactly
                    // like any other. Nothing looks this key up by path — the
                    // two find() sites want the live entry, which is the one the
                    // load below installs.
                    auto node = m_loadedMeshes.extract(it);
                    node.key() = key + "\n#superseded:"
                               + std::to_string(++m_useClock);
                    m_loadedMeshes.insert(std::move(node));
                    // `it` is dead here; the fall-through uses only `key`.
                }
                else { ++it->second.refs; return it->second.h; }
            } else {
                ++it->second.refs;
                return it->second.h;
            }
        }
    }

    // A full load: the skin is what THIS load registers, and empty otherwise.
    if (outSkin) *outSkin = MeshSkin{};

    std::filesystem::path absPath(cookedPath);
    if (absPath.is_relative() && !m_cacheRoot.empty())
        absPath = m_cacheRoot / absPath;

    assetlib::MeshAsset asset;
    if (!assetlib::loadMesh(asset, absPath)) {
        LOG_ERROR("AssetService", "Failed to load cooked mesh: %s", cookedPath);
        return {};
    }

    const auto& hdr = asset.header;
    // Static (48B Vertex) or v3 skinned (68B SkinnedVertex + bones + ozz
    // archives). Anything else is a stale cook.
    // The engine's shaders read two vertex formats; the flags say which.
    const bool skinned = hdr.version >= 3 && hdr.boneCount > 0
                      && hdr.vertexFlags == SkinnedVertex::kVertexFlags;
    if (hdr.vertexFlags != Vertex::kVertexFlags && !skinned) {
        LOG_ERROR("AssetService",
            "Stride mismatch: cooked=%u runtime=%zu — re-cook needed: %s",
            hdr.vertexStride, sizeof(Vertex), cookedPath);
        return {};
    }
    if (skinned && (!m_skeletons || !m_clips)) {
        LOG_ERROR("AssetService", "skinned cooked mesh but no skeleton/clip "
                  "registries wired: %s", cookedPath);
        return {};
    }

    auto* vertexMem = gpu::copy(asset.vertexData.data(),
                                  static_cast<uint32_t>(asset.vertexData.size()));
    auto* indexMem  = gpu::copy(asset.indexData.data(),
                                  static_cast<uint32_t>(asset.indexData.size()));

    gpu::VertexBufferHandle vbh = gpu::createVertexBuffer(vertexMem, hdr.vertexFlags);
    gpu::IndexBufferHandle  ibh = (hdr.indexStride == 4)
        ? gpu::createIndexBuffer(indexMem, gpu::IndexFormat::U32)
        : gpu::createIndexBuffer(indexMem, gpu::IndexFormat::U16);

    if (!vbh.valid() || !ibh.valid()) {
        gpu::destroy(vbh);
        gpu::destroy(ibh);
        LOG_ERROR("AssetService", "GPU buffer creation failed: %s", cookedPath);
        return {};
    }

    Mesh mesh(vbh, ibh, hdr.indexCount);
    mesh.boundsMin  = { hdr.boundsMin[0], hdr.boundsMin[1], hdr.boundsMin[2] };
    mesh.boundsMax  = { hdr.boundsMax[0], hdr.boundsMax[1], hdr.boundsMax[2] };
    mesh.sourcePath = absPath.string();

    const auto sourceDir = absPath.parent_path();
    std::vector<MaterialHandle> matHandles;
    matHandles.reserve(asset.materials.size());

    // Every resolveTexture below is an ACQUIRE on m_texCache. Record the key of
    // each so unloadMesh can release exactly them — see MeshResidency::textureKeys.
    std::vector<std::string> texKeys;
    const auto noteAcquired = [&](TextureHandle t) {
        if (!t.valid()) return;
        if (std::string k = m_texCache.keyFor(t); !k.empty())
            texKeys.push_back(std::move(k));
    };

    for (uint32_t mi = 0; mi < static_cast<uint32_t>(asset.materials.size()); ++mi) {
        const auto& cm = asset.materials[mi];
        // Phase 5 step 4: a mesh-embedded material becomes the standard
        // shader's DECLARED form right here, so nothing downstream has to know
        // it came from geometry rather than a .cmat.
        TextureHandle base, norm;
        std::string   baseName, normName;
        if (cm.flags & assetlib::kMatFlag_HasBaseColor) {
            base     = resolveTexture(cm.baseColorPath, sourceDir);
            noteAcquired(base);
            baseName = cm.baseColorPath;
        }
        if (cm.flags & assetlib::kMatFlag_HasNormalMap) {
            norm     = resolveTexture(cm.normalMapPath, sourceDir);
            noteAcquired(norm);
            normName = cm.normalMapPath;
        }
        Material mat = Material::standard(cm.baseColorFactor, cm.roughness,
                                          cm.metallic, base, norm);
        mat.baseColorName = std::move(baseName);
        mat.normalMapName = std::move(normName);
        matHandles.push_back(m_materials.addMaterial(std::move(mat)));
    }

    // The mesh's material is its FIRST SUBMESH's, not the file's first material.
    // It used to be matHandles[0] unconditionally, and a single-submesh mesh
    // (no ranges are built for it, below) drew with whatever the file listed
    // first. For an OBJ that is Assimp's untextured default, so every cooked
    // single-material OBJ rendered white (WO-013, cooked_texture_resolution_test).
    if (!matHandles.empty()) {
        const uint32_t first = asset.submeshes.empty() ? 0u : asset.submeshes[0].materialIndex;
        mesh.material = matHandles[first < matHandles.size() ? first : 0u];
    }

    // A skinned mesh with bone maps lists every range, one included: each
    // draw gathers its own range's bones (WO-053).
    const bool boneMaps = skinned && !asset.boneMap.empty();
    if (asset.submeshes.size() > 1 || boneMaps) {
        for (const auto& sub : asset.submeshes) {
            SubmeshRange range;
            range.indexOffset = sub.indexOffset;
            range.indexCount  = sub.indexCount;
            range.material    = (sub.materialIndex < matHandles.size())
                ? matHandles[sub.materialIndex] : mesh.material;
            if (boneMaps) { range.boneMapOffset = sub.boneMapOffset; range.boneMapCount = sub.boneMapCount; }
            mesh.submeshes.push_back(range);
        }
    }
    if (boneMaps) mesh.boneMap = asset.boneMap;

    MeshHandle result = m_meshes.addMesh(std::move(mesh));
    if (!result.valid()) {   // the registry is full, and said so (WO-115): as a failed load
        for (MaterialHandle mh : matHandles) m_materials.removeMaterial(mh);
        return {};
    }

    // Publish into the shared cache so the next reference to this path reuses
    // these buffers. Residency bytes match what the async drain records, so
    // evictOverBudget accounts for sync-loaded meshes too instead of treating
    // them as free.
    // ── The cooked LOD chain ────────────────────────────────────────────────
    // Each level is a real Mesh with its own buffers: the whole point is that a
    // coarser level costs FEWER triangles, so it cannot share level 0's index
    // buffer.
    //
    // Levels carry their PARENT'S MATERIAL GROUPS (cooked v5). They used to be
    // one range drawn with material[0], which meant a prop with two material
    // groups changed colour the moment it crossed a threshold — half the
    // MegaKit. Decimation rebuilds the index buffer group by group so the ranges
    // survive; a v4 file (or a genuinely single-material mesh) has no table,
    // which correctly reads as one range over the whole buffer.
    std::vector<MeshHandle> lodHandles;
    uint64_t lodBytes = 0;
    if (result.valid() && !asset.lods.empty() && !skinned) {
        for (const auto& lvl : asset.lods) {
            // indexData, not indexCount: the count is what gets handed to the GPU
            // as a draw range, and the loader now guarantees the two agree — but
            // the buffers are what the staging copy reads, so test those.
            if (lvl.indexData.empty() || lvl.vertexData.empty()) continue;
            auto* lv = gpu::copy(lvl.vertexData.data(),
                                  (uint32_t)lvl.vertexData.size());
            auto* li = gpu::copy(lvl.indexData.data(),
                                  (uint32_t)lvl.indexData.size());
            gpu::VertexBufferHandle lvb =
                gpu::createVertexBuffer(lv, hdr.vertexFlags);
            gpu::IndexBufferHandle lib = (hdr.indexStride == 4)
                ? gpu::createIndexBuffer(li, gpu::IndexFormat::U32)
                : gpu::createIndexBuffer(li, gpu::IndexFormat::U16);
            if (!lvb.valid() || !lib.valid()) {
                gpu::destroy(lvb);
                gpu::destroy(lib);
                // A level that fails to allocate is not fatal: extraction walks
                // back toward finer levels and counts the fallback. Losing
                // detail budget beats losing the object.
                LOG_WARN("AssetService", "LOD level buffer creation failed: %s",
                         cookedPath);
                break;
            }
            Mesh lm(lvb, lib, lvl.indexCount);
            // Level 0's bounds, deliberately — extraction culls and picks the
            // level from ONE sphere, so a level must not carry a different one.
            lm.boundsMin  = { hdr.boundsMin[0], hdr.boundsMin[1], hdr.boundsMin[2] };
            lm.boundsMax  = { hdr.boundsMax[0], hdr.boundsMax[1], hdr.boundsMax[2] };
            // Level 0's material rule (above): the first submesh's, not index 0.
            {
                const uint32_t first = lvl.submeshes.empty() ? 0u : lvl.submeshes[0].materialIndex;
                lm.material = matHandles.empty() ? MaterialHandle{}
                            : matHandles[first < matHandles.size() ? first : 0u];
            }
            lm.sourcePath = absPath.string();
            // The level's own material groups, resolved against the SAME
            // material handles as level 0 — the cooker stores an index into the
            // mesh's embedded material list, which is what matHandles is.
            for (const auto& sub : lvl.submeshes) {
                SubmeshRange range;
                range.indexOffset = sub.indexOffset;
                range.indexCount  = sub.indexCount;
                range.material    = (sub.materialIndex < matHandles.size())
                    ? matHandles[sub.materialIndex] : lm.material;
                lm.submeshes.push_back(range);
            }
            const MeshHandle lh = m_meshes.addMesh(std::move(lm));
            if (!lh.valid()) break;
            lodHandles.push_back(lh);
            lodBytes += (uint64_t)lvl.vertexData.size() + (uint64_t)lvl.indexData.size();
        }
        if (outLods) outLods->levels = lodHandles;
    }

    if (result.valid()) {
        const uint64_t bytes = (uint64_t)asset.vertexData.size()
                             + (uint64_t)asset.indexData.size() + lodBytes;
        std::lock_guard<std::mutex> lk(m_loadedMtx);
        MeshResidency& entry = m_loadedMeshes[key];
        entry = { result, bytes, ++m_useClock, lodHandles, std::move(texKeys) };
        entry.staticMesh = !skinned;
    }

    // Skinned payload: decode + register the skeleton and embedded clips
    // (shared decode with the editor's AsyncLoader — animation/cooked_skin.h).
    if (skinned) {
        Skeleton skel = anim::decodeCookedSkeleton(asset);
        if (!skel.ozz) {
            LOG_WARN("AssetService", "cooked skeleton blob unreadable — "
                     "bind pose only: %s", cookedPath);
        } else {
            SkeletonHandle sh = m_skeletons->add(std::move(skel));
            MeshSkin skin;
            skin.skeleton = sh;
            for (auto& clip : anim::decodeCookedClips(asset))
                skin.clips.push_back(m_clips->add(std::move(clip)));
            LOG_SUCCESS("AssetService", "COOKED skinned: %s — %u bones, "
                        "%zu clip(s), no source parse", cookedPath,
                        hdr.boneCount, skin.clips.size());
            {   // Kept with the entry, so a later hit hands the same skin back.
                std::lock_guard<std::mutex> lk(m_loadedMtx);
                auto e = m_loadedMeshes.find(key);
                if (e != m_loadedMeshes.end() && e->second.h.id == result.id) e->second.skin = skin;
            }
            if (outSkin) *outSkin = std::move(skin);
        }
    }

    LOG_SUCCESS("AssetService", "Loaded mesh: %s (handle=%u verts=%u idx=%u mats=%zu)",
                cookedPath, result.id,
                hdr.vertexCount, hdr.indexCount, asset.materials.size());
    return result;
}

// ═══════════════════════════════════════════════════════════════════════════
// Sync loadTexture
// ═══════════════════════════════════════════════════════════════════════════

TextureHandle AssetService::loadTexture(const char* cookedPath) {
    if (!cookedPath || cookedPath[0] == '\0') return {};
    std::filesystem::path absPath(cookedPath);
    if (absPath.is_relative() && !m_cacheRoot.empty())
        absPath = m_cacheRoot / absPath;
    return loadTextureFromCooked(absPath);
}

void AssetService::buildMaterialIndex() {
    if (m_materialIndexBuilt) return;
    // NOT latched yet. m_cacheRoot is late-bound (setProjectRoot, at project
    // open), and the editor boots projectless into the project hub — so an
    // early caller (the material picker) would otherwise mark the index
    // built-and-empty for the whole process and no material would ever resolve
    // again after a project opened. Nothing to scan is not the same as scanned.
    if (m_cacheRoot.empty()) return;

    std::error_code ec;
    const auto dir = m_cacheRoot / "materials";
    // Sorted (the mount lists in order), so a duplicated name resolves the
    // same way on every machine rather than depending on directory order.
    const std::vector<std::filesystem::path> files = content::mount().list(dir, ".cooked");
    if (files.empty() && !std::filesystem::exists(dir, ec)) return;
    m_materialIndexBuilt = true;
    m_materialDirTime = std::filesystem::last_write_time(dir, ec);
    m_materialDirFiles = files.size();

    for (const auto& f : files) {
        assetlib::MaterialAsset ma;
        if (!assetlib::loadMaterial(ma, f) || ma.name.empty()) continue;
        if (!m_materialByName.emplace(ma.name, f).second)
            LOG_WARN("AssetService", "two cooked materials are both named "
                     "\"%s\" — the first wins (stale cook?)", ma.name.c_str());
    }
    LOG_INFO("AssetService", "indexed %zu cooked material(s)",
             m_materialByName.size());
}

bool AssetService::refreshMaterialIndex() {
    // A shipped game's packs never change under it.
    if (m_cacheRoot.empty() || content::mount().packed()) return false;
    std::error_code ec;
    const auto dir = m_cacheRoot / "materials";
    if (!std::filesystem::exists(dir, ec)) return false;
    if (m_materialIndexBuilt) {
        // A cook writes a new file (a new name) or replaces one (the same
        // name, new bytes): either moves the folder's time or its count.
        size_t n = 0;
        for (const auto& e : std::filesystem::directory_iterator(dir, ec))
            n += e.path().extension() == ".cooked";
        if (std::filesystem::last_write_time(dir, ec) == m_materialDirTime && n == m_materialDirFiles) return false;
    }
    m_materialIndexBuilt = false;
    m_materialByName.clear();
    buildMaterialIndex();
    return true;
}

std::string AssetService::materialNameOf(MaterialHandle h) const {
    const auto it = m_materialByHandle.find(h.id);
    return it == m_materialByHandle.end() ? std::string{} : it->second;
}

std::vector<std::string> AssetService::materialNames() {
    buildMaterialIndex();
    std::vector<std::string> out;
    out.reserve(m_materialByName.size());
    for (const auto& [n, _] : m_materialByName) out.push_back(n);
    std::sort(out.begin(), out.end());
    return out;
}

MaterialHandle AssetService::loadMaterialAsset(const char* name) {
    if (!name || name[0] == '\0') return {};
    const std::string key = name;

    // One Material per name. A spawner calling this per entity is the expected
    // usage, and allocating a registry slot per spawn would leak steadily.
    if (const auto it = m_materialLoaded.find(key); it != m_materialLoaded.end())
        return it->second;

    buildMaterialIndex();
    const auto it = m_materialByName.find(key);
    if (it == m_materialByName.end()) {
        // The miss is deliberately NOT memoized: the index is already a cache,
        // and a second one layered on top would be a second thing to invalidate
        // for no gain — the lookup it saves is one hash probe. What must not
        // repeat is the DIAGNOSTIC: building the known-names list allocates,
        // sorts and concatenates, and a spawner asking per entity for a
        // misspelled name would pay that plus a log line every frame.
        //
        // NOTE: m_materialIndexBuilt latches after the first successful scan,
        // so a material cooked LATER in this process is not picked up by either
        // path. Live re-cook needs index invalidation, which nothing requests
        // yet — see materialNames().
        if (m_materialMissWarned.insert(key).second) {
            std::string known;
            for (const auto& n : materialNames()) {
                if (!known.empty()) known += ", ";
                known += n;
            }
            LOG_ERROR("AssetService", "no cooked material named \"%s\" (have: %s)",
                      name, known.empty() ? "none" : known.c_str());
        }
        return {};
    }
    const std::filesystem::path absPath = it->second;

    assetlib::MaterialAsset ma;
    if (!assetlib::loadMaterial(ma, absPath)) {
        LOG_ERROR("AssetService", "cannot load cooked material: %s",
                  absPath.string().c_str());
        return {};
    }

    Material mat;
    // No `dataDriven` flag any more — every material is. What distinguishes a
    // .cmat is that it NAMES its shader, which is what routes it to a program
    // of its own rather than the built-in one.
    mat.shaderName  = ma.shaderName;
    mat.featureMask = ma.featureMask;
    mat.doubleSided = ma.doubleSided;

    // Blocks are copied verbatim. The cooker already resolved every name,
    // checked arity and filled defaults against the shader's declared
    // interface, so there is nothing left to validate here — validating again
    // would be a second, drifting source of truth.
    mat.blocks.reserve(ma.uniforms.size());
    for (const auto& u : ma.uniforms)
        mat.blocks.push_back({ u.name, u.values });

    // Textures go through the same dedup/residency path as everything else, so
    // a material sharing an image with a mesh does not upload it twice.
    // Resolved relative to the PROJECT root: a .material names source paths
    // ("textures/rust.png") the way an author typed them.
    mat.textureBinds.reserve(ma.textures.size());
    for (const auto& t : ma.textures) {
        Material::TextureBind bind;
        bind.name     = t.name;
        bind.uniform  = t.uniform;
        bind.stage    = t.stage;
        bind.fallback = t.fallback;
        // The COOKED reference first, and it is the only one that works in a
        // shipped dist: there is no registry there, so `path` — a project
        // source path — resolves to nothing. engine_build fills this in when
        // packaging. Empty in a dev project, where the registry lookup below
        // is both available and authoritative.
        if (!t.cooked.empty() && !m_cacheRoot.empty()) {
            const auto abs = m_cacheRoot / t.cooked;
            std::error_code ec;
            if (content::mount().exists(abs))
                bind.texture = loadTextureFromCooked(abs);
            if (!bind.texture.valid())
                LOG_WARN("AssetService", "material %s: cooked texture %s is "
                         "missing or unreadable — the package is incomplete",
                         ma.name.c_str(), t.cooked.c_str());
        }
        if (!bind.texture.valid() && !t.path.empty()) {
            bind.texture = resolveTexture(t.path.c_str(), m_projectRoot);
            if (!bind.texture.valid())
                LOG_WARN("AssetService", "material %s: texture %s did not "
                         "load — binding the %s fallback", ma.name.c_str(),
                         t.path.c_str(),
                         t.fallback.empty() ? "default" : t.fallback.c_str());
        }
        mat.textureBinds.push_back(std::move(bind));
    }

    const MaterialHandle h = m_materials.addMaterial(std::move(mat), ma.name.c_str());
    if (!h.valid()) return {};   // the registry is full, and said so (WO-115): not cached
    m_materialLoaded.emplace(key, h);
    // insert_or_assign, not emplace: addMaterial reuses freed slots, so this id
    // may still carry the name of a material unloaded some other way.
    m_materialByHandle.insert_or_assign(h.id, key);
    m_materialMissWarned.erase(key);   // it exists now; a future miss is news again
    LOG_INFO("AssetService", "Loaded material: %s -> shader \"%s\" "
             "(%zu block(s), %zu texture(s), features 0x%x)",
             ma.name.c_str(), ma.shaderName.c_str(), ma.uniforms.size(),
             ma.textures.size(), ma.featureMask);
    return h;
}

// ═══════════════════════════════════════════════════════════════════════════
// Unload / Query
// ═══════════════════════════════════════════════════════════════════════════

bool AssetService::unloadMesh(MeshHandle h) {
    // ── FORGET THE CACHE ENTRY, or the next load returns a recycled slot ─────
    // AssetRegistry::removeMesh pushes the slot onto its free list, and the next
    // addMesh pops it. The dedup map keys a cooked path to a HANDLE, and
    // Handle::valid() is just `id != 0` — it never consults the registry. So an
    // entry left behind here is not merely stale: after any other mesh loads
    // into that slot, `loadMesh(samePath)` hits the cache, believes the handle
    // is live, and hands back A DIFFERENT MESH. Wrong geometry, no crash, and
    // nothing in the log.
    //
    // Levels are matched too, so unloading one does not leave the entry offering
    // a destroyed level to the next caller. Destruction does NOT cascade: every
    // path that receives a chain (SceneService) unloads the levels it was given,
    // and cascading here would free level 0 out from under a second scene that
    // shares it.
    //
    // ── AND IT CAN BE SHARED (BUG-0052) ─────────────────────────────────────
    // This map dedups by path, so N loads of one .cmesh hand N callers the SAME
    // handle. This function used to end in an unconditional
    // `m_meshes.removeMesh(h)`, which destroyed the mesh for all of them on the
    // first call — and because removeMesh recycles the slot with no generation
    // counter, the survivors went on to draw a live WRONG mesh rather than
    // nothing. That is exactly BUG-0051, which was fixed for textures in
    // unloadTexture twenty lines below, and it is reachable the same way: Lua's
    // assets.unloadMesh.
    //
    // So a load/unload PAIR is what this counts. Only the last one destroys.
    bool destroy = true;
    {
        std::lock_guard<std::mutex> lk(m_loadedMtx);
        for (auto it = m_loadedMeshes.begin(); it != m_loadedMeshes.end(); ) {
            const bool isLevel0 = it->second.h.id == h.id;
            const bool isLevel  = std::find_if(it->second.lods.begin(),
                                               it->second.lods.end(),
                                               [&](MeshHandle l) { return l.id == h.id; })
                                  != it->second.lods.end();
            if (!isLevel0 && !isLevel) { it = std::next(it); continue; }

            // Another holder is still using it: give back one reference and
            // leave everything else alone. Not the entry, not the textures, and
            // above all not the registry slot.
            //
            // Only level 0 carries the count — a LOD level is not independently
            // loadable, so `unloadMesh(level)` is the chain owner disposing of a
            // piece it was handed and must retire the whole entry, which is the
            // behaviour the comment above describes.
            if (isLevel0 && it->second.refs > 1) {
                --it->second.refs;
                destroy = false;
                it = std::next(it);
                continue;
            }

            // GIVE BACK THE TEXTURE REFERENCES THIS MESH TOOK. loadMesh acquires
            // one per material texture; this released none of them, so a scene's
            // textures stayed at refs > 0 after it was unloaded. Invisible until
            // texture eviction was wired — at which point the cache correctly
            // refused to evict them and the budget reclaimed nothing on the
            // normal path, which is the only path a game uses.
            //
            // Safe to release under m_loadedMtx: release() only decrements. It
            // never destroys and never calls the destroyer, which is what would
            // re-enter this lock through dropAsyncTexture.
            for (const std::string& k : it->second.textureKeys)
                m_texCache.release(k);

            it = m_loadedMeshes.erase(it);
        }
    }
    // A surviving holder means the mesh stays. Returning TRUE is deliberate: the
    // caller's unload succeeded — it gave back the reference it took — and the
    // resource simply outlives it. `false` here would read as "that handle was
    // not loaded", which is a different and untrue thing.
    if (!destroy) return true;
    return m_meshes.removeMesh(h);
}
bool AssetService::unloadTexture(TextureHandle h) {
    // A texture can be SHARED. m_texCache dedups by path and refcounts, so two
    // materials referencing the same .ctex hold one handle between them — and
    // this used to be `return m_textures.removeTexture(h);`, which destroyed it
    // on the first unload regardless. The second material then drew from a freed
    // slot, and because TextureRegistry recycles slots off a free list with no
    // generation counter, that slot soon belonged to an unrelated texture.
    // Renders something plausible, hides the problem — the same failure
    // unloadMaterial's name-cache invalidation below exists to prevent.
    //
    // Two populations, and they need different handling:
    if (const std::string key = m_texCache.keyFor(h); !key.empty()) {
        // CACHE-OWNED (the sync cooked path). Drop one reference and stop. The
        // cache decides when the resource actually dies — refs == 0 means
        // EVICTABLE, NOT DEAD (render/gpu_resource_cache.h), and its destroyer
        // does the registry removal.
        //
        // CONSEQUENCE, stated because it is a real behaviour change: nothing
        // currently calls evictOverBudget() on this cache and no budget is set,
        // so a cache-owned texture is now retained until one of those is wired.
        // That is the ctor's existing "eviction needs the reference counts to be
        // complete first" gap, and retaining is the correct side to err on —
        // exceeding a budget is recoverable, drawing from a freed slot is not.
        return m_texCache.release(key);
    }

    // NOT CACHE-OWNED: the async drain (drainOne adds to the registry directly)
    // and importer-created textures. Nothing else references these through a
    // refcount, so a direct removal is right — but the async path->handle map
    // must let go in the same operation, or queryTexture() keeps handing out a
    // handle whose slot has been recycled.
    dropAsyncTexture(h);
    return m_textures.removeTexture(h);
}

// Forget any async path -> handle entry naming `h`. Called wherever a texture
// actually dies: the direct-unload path above, and the cache's destroyer.
void AssetService::dropAsyncTexture(TextureHandle h) {
    if (!m_async) return;
    std::lock_guard<std::mutex> lk(m_loadedMtx);
    for (auto it = m_async->loadedTextures.begin();
         it != m_async->loadedTextures.end(); ) {
        it = (it->second.id == h.id) ? m_async->loadedTextures.erase(it)
                                     : std::next(it);
    }
}
bool AssetService::releasableMaterial(MaterialHandle h) const {
    return m_materials.getMaterial(h) &&
           (m_materialByHandle.count(h.id) || m_materialMadeInCode.count(h.id));
}

bool AssetService::unloadMaterial(MaterialHandle h) {
    if (!releasableMaterial(h) || !m_materials.removeMaterial(h)) return false;
    m_materialMadeInCode.erase(h.id);
    // The name cache must let go in the same breath. MaterialHandle is a bare
    // slot index over a free list with no generation counter, so the next
    // addMaterial hands this exact id back out — and a stale entry here would
    // make loadMaterialAsset("rust") return whatever material now owns the slot.
    // Renders something plausible, hides the problem: the one outcome
    // loadMaterialAsset is documented to refuse.
    if (const auto it = m_materialByHandle.find(h.id); it != m_materialByHandle.end()) {
        m_materialLoaded.erase(it->second);
        m_materialByHandle.erase(it);
    }
    return true;
}

MaterialHandle AssetService::addStandardMaterial(const float baseColor[4], float roughness, float metallic, const char* what) {
    const MaterialHandle h = m_materials.addMaterial(Material::standard(baseColor, roughness, metallic), what);
    if (h.valid()) m_materialMadeInCode.insert(h.id);
    return h;
}

size_t AssetService::meshCount()     const { return m_meshes.meshCount(); }
size_t AssetService::textureCount()  const { return m_textures.textureCount(); }
size_t AssetService::materialCount() const { return m_materials.materialCount(); }

// ═══════════════════════════════════════════════════════════════════════════
// Sync internal helpers
// ═══════════════════════════════════════════════════════════════════════════

TextureHandle AssetService::loadTextureFromCooked(
        const std::filesystem::path& absPath) {
    // Keyed by the cooked path, normalised so "a/./b.ctex" and "a/b.ctex" are
    // one resource. The ENTIRE load is the factory, so a cache hit skips the
    // file read as well as the upload — the previous code re-read and
    // re-uploaded the same texture for every material that referenced it.
    //
    // Path, not content hash: the hash the DDC computes at cook time is not
    // carried in the .ctex header (which is full at 32 bytes), so two
    // byte-identical textures at different paths still upload twice. That is a
    // format change, tracked as a follow-up; path identity already removes the
    // duplicates that actually occur.
    const std::string key = absPath.lexically_normal().generic_string();

    TextureHandle out{};
    const bool ok = m_texCache.acquire(
        key, absPath.filename().string(),
        [&](TextureHandle& created, size_t& bytes) {
            assetlib::TextureAsset texAsset;
            if (!assetlib::loadTexture(texAsset, absPath)) {
                LOG_ERROR("AssetService", "Failed to load cooked texture: %s",
                          absPath.string().c_str());
                return false;
            }

            // Format-aware: BC7/BC5 blocks + mips upload as-is. The two
            // refusals this used to get from createCookedTexture (unknown
            // format id, format the GPU cannot sample) now live in
            // gpu::createTexture2D, which is the only door.
            // Pre-checked, so the staging copy below is never spent on a
            // payload createTexture2D would refuse (render/gpu.h).
            const std::string texName = absPath.filename().string();
            const gpu::ColourSpace cs = cookedColourSpace(texAsset.header,
                                                          texName.c_str());
            if (!gpu::textureFormatSupported(texAsset.header.format, cs)) {
                LOG_ERROR("AssetService", "unsupported texture format: %s",
                          absPath.string().c_str());
                return false;
            }
            if (!gpu::textureSizeMatches(texAsset.header.width, texAsset.header.height, texAsset.header.mipCount, texAsset.header.format, texAsset.pixels.size())) {
                LOG_ERROR("AssetService", "texture payload does not match its header "
                          "(truncated or damaged; re-cook): %s", absPath.string().c_str());
                return false;
            }
            gpu::TextureHandle th = gpu::createTexture2D(
                (uint16_t)texAsset.header.width,
                (uint16_t)texAsset.header.height,
                (uint16_t)(texAsset.header.mipCount ? texAsset.header.mipCount : 1),
                texAsset.header.format, cs,
                gpu::copy(texAsset.pixels.data(), (uint32_t)texAsset.pixels.size()));
            if (!th.valid()) {
                LOG_ERROR("AssetService", "GPU texture creation failed: %s",
                          absPath.string().c_str());
                return false;
            }

            Texture tex(th,
                        static_cast<uint16_t>(texAsset.header.width),
                        static_cast<uint16_t>(texAsset.header.height));

            created = m_textures.addTexture(std::move(tex));
            // GPU cost is the uploaded payload: BC blocks + the whole mip
            // chain, which is what the .ctex already holds.
            bytes = texAsset.pixels.size();
            LOG_INFO("AssetService", "Loaded texture: %s (%ux%u, handle=%u, %.1f MB)",
                     absPath.filename().string().c_str(),
                     texAsset.header.width, texAsset.header.height, created.id,
                     (double)bytes / (1024.0 * 1024.0));
            return true;
        },
        out);

    return ok ? out : TextureHandle{};
}

TextureHandle AssetService::resolveTexture(
        const char* texPath, const std::filesystem::path& sourceDir) {
    if (!texPath || texPath[0] == '\0') return {};

    // Sibling .ctex beside the cooked mesh — see resolveTextureGPU for why the
    // registry cannot resolve these. loadTextureFromCooked is cache-backed, so
    // two materials naming the same sibling share one upload.
    {
        std::error_code sec;
        const auto direct = sourceDir / texPath;
        if (content::mount().exists(direct)) {
            // Existing is not the same as PARSING. This step used to return
            // whatever the load produced, failure included, and that made every
            // .material texture unresolvable: a material names a SOURCE asset
            // ("assets/tex/brick.jpeg") relative to the project root, so the
            // file at that path exists — it is the source image, not a cooked
            // .ctex. Parsing it as one fails, and returning that failure
            // short-circuited the registry lookup below that would have found
            // the real cooked output. Every textured material silently bound
            // its white fallback.
            //
            // The async twin (resolveTextureGPU) always had this right; only
            // the sync path was wrong, which is why nothing caught it — and
            // why the one sample .material in the tree has no textures.
            if (TextureHandle h = loadTextureFromCooked(direct); h.valid())
                return h;
        }
    }

    if (m_assetLib && !m_projectRoot.empty()) {
        std::filesystem::path absTexPath = sourceDir / texPath;
        std::error_code ec;
        auto relPath = std::filesystem::relative(absTexPath, m_projectRoot, ec);
        if (!ec) {
            auto rec = m_assetLib->findBySourcePath(relPath.generic_string());
            if (rec && rec->state == assetlib::AssetState::Ready
                    && !rec->cookedPath.empty()) {
                auto cookedAbs = m_cacheRoot / rec->cookedPath;
                if (content::mount().exists(cookedAbs))
                    return loadTextureFromCooked(cookedAbs);
            }
        }
    }

    LOG_WARN("AssetService", "Could not resolve texture: %s (from %s)",
             texPath, sourceDir.string().c_str());
    return {};
}

// ═══════════════════════════════════════════════════════════════════════════
// Async: worker lifecycle
// ═══════════════════════════════════════════════════════════════════════════

void AssetService::ensureWorker() {
    if (m_async) return;
    m_async = std::make_unique<AsyncState>();
    m_async->worker = engine::threads::start([this] { workerLoop(); });
}

void AssetService::workerLoop() {
    while (m_async->running) {
        AsyncState::Request req;
        {
            std::unique_lock<std::mutex> lk(m_async->pendingMtx);
            m_async->pendingCV.wait(lk, [this] {
                return !m_async->pending.empty() || !m_async->running;
            });
            if (!m_async->running && m_async->pending.empty()) break;
            req = std::move(m_async->pending.front());
            m_async->pending.pop();
        }

        ReadyAsset result;
        result.type = req.type;
        result.key  = req.key;

        if (req.type == ReadyAsset::kMesh) {
            // ── Parse cooked mesh on worker thread ──────────────────
            assetlib::MeshAsset asset;
            if (!assetlib::loadMesh(asset, req.absPath)) {
                result.error = "Failed to load cooked mesh";
            } else if (asset.header.vertexFlags != Vertex::kVertexFlags) {
                result.error = "Stride mismatch — re-cook needed";
            } else {
                const auto& hdr = asset.header;
                result.vertexMem  = gpu::copy(asset.vertexData.data(),
                                    static_cast<uint32_t>(asset.vertexData.size()));
                result.indexMem   = gpu::copy(asset.indexData.data(),
                                    static_cast<uint32_t>(asset.indexData.size()));
                result.indexCount  = hdr.indexCount;
                result.indexStride = hdr.indexStride;
                result.vertexFlags = hdr.vertexFlags;
                std::memcpy(result.boundsMin, hdr.boundsMin, sizeof(result.boundsMin));
                std::memcpy(result.boundsMax, hdr.boundsMax, sizeof(result.boundsMax));
                result.sourcePath = req.absPath;

                // Submeshes
                if (asset.submeshes.size() > 1) {
                    for (const auto& sub : asset.submeshes)
                        result.submeshes.push_back({sub.indexOffset, sub.indexCount,
                                                     sub.materialIndex});
                }

                // Materials + texture resolution (all I/O on worker)
                //
                // STAGE EACH .ctex ONCE PER MESH. Materials routinely share an
                // image — the fps_shooter pistol has 4 material references to
                // 2 files after the cooker's content dedup — and staging each
                // reference separately read the file and staged it again,
                // uploading the same texture twice.
                //
                // The skip has to happen HERE, on the worker, not at the drain:
                // staging memory from copy() is only freed when a create call
                // consumes it, so dropping an already-allocated duplicate at
                // the drain would leak it. Not allocating is the only safe
                // form of "don't upload this twice".
                //
                // Scope is ONE MESH. Cross-mesh sharing still uploads twice;
                // that needs the worker to consult the (main-thread) texture
                // cache safely and is the next step.
                const auto sourceDir = std::filesystem::path(req.absPath).parent_path();
                std::unordered_map<std::string, uint32_t> stagedTex; // name -> first user
                for (uint32_t mi = 0; mi < static_cast<uint32_t>(asset.materials.size()); ++mi) {
                    const auto& cm = asset.materials[mi];
                    MatGPU mg;
                    std::memcpy(mg.baseColorFactor, cm.baseColorFactor, 16);
                    mg.roughness = cm.roughness;
                    mg.metallic  = cm.metallic;

                    // The NAME is always recorded, staged or not: it is what
                    // the drain uses to resolve a skipped material to the
                    // handle the first one created.
                    if (cm.flags & assetlib::kMatFlag_HasBaseColor) {
                        mg.baseColorName = cm.baseColorPath;
                        if (stagedTex.emplace(cm.baseColorPath, mi).second)
                            mg.baseColor = resolveTextureGPU(cm.baseColorPath,
                                               sourceDir, m_assetLib,
                                               m_projectRoot, m_cacheRoot);
                    }
                    if (cm.flags & assetlib::kMatFlag_HasNormalMap) {
                        mg.normalMapName = cm.normalMapPath;
                        if (stagedTex.emplace(cm.normalMapPath, mi).second)
                            mg.normalMap = resolveTextureGPU(cm.normalMapPath,
                                               sourceDir, m_assetLib,
                                               m_projectRoot, m_cacheRoot);
                    }
                    result.materials.push_back(std::move(mg));
                }
                result.success = true;
                LOG_INFO("AssetService", "Worker parsed mesh: %s (verts=%u idx=%u)",
                         req.key.c_str(), hdr.vertexCount, hdr.indexCount);
            }
        } else {
            // ── Parse cooked texture on worker thread ───────────────
            assetlib::TextureAsset texAsset;
            if (!assetlib::loadTexture(texAsset, req.absPath)) {
                result.error = "Failed to load cooked texture";
            } else {
                result.texData = stageTexGPU(texAsset);
                result.success = true;
                LOG_INFO("AssetService", "Worker parsed texture: %s (%ux%u)",
                         req.key.c_str(), texAsset.header.width, texAsset.header.height);
            }
        }

        if (!result.success)
            LOG_ERROR("AssetService", "Worker failed: %s — %s",
                      req.key.c_str(), result.error.c_str());

        {
            std::lock_guard<std::mutex> lk(m_async->readyMtx);
            m_async->ready.push(std::move(result));
        }
    }
}

// ═══════════════════════════════════════════════════════════════════════════
// Async: loadMeshAsync / loadTextureAsync
// ═══════════════════════════════════════════════════════════════════════════

void AssetService::loadMeshAsync(const char* cookedPath) {
    if (!cookedPath || cookedPath[0] == '\0') return;
    ensureWorker();

    std::string key = resolvePath(cookedPath);

    // Already loaded? (A fresh request also clears any recorded failure —
    // explicit retry semantics — and stamps use for the LRU.)
    {
        std::lock_guard<std::mutex> lk(m_loadedMtx);
        if (auto it = m_loadedMeshes.find(key);
            it != m_loadedMeshes.end()) {
            it->second.lastUse = ++m_useClock;
            return;
        }
        m_async->failedKeys.erase(key);
    }
    // Already in-flight?
    {
        std::lock_guard<std::mutex> lk(m_async->pendingMtx);
        if (m_async->inFlight.count(key)) return;
        m_async->inFlight.insert(key);
        m_async->pending.push({ReadyAsset::kMesh, key, key});
    }
    m_async->pendingCV.notify_one();
}

void AssetService::loadTextureAsync(const char* cookedPath) {
    if (!cookedPath || cookedPath[0] == '\0') return;
    ensureWorker();

    std::string key = resolvePath(cookedPath);

    {
        std::lock_guard<std::mutex> lk(m_loadedMtx);
        if (m_async->loadedTextures.count(key)) return;
        m_async->failedKeys.erase(key);              // retry semantics
    }
    {
        std::lock_guard<std::mutex> lk(m_async->pendingMtx);
        if (m_async->inFlight.count(key)) return;
        m_async->inFlight.insert(key);
        m_async->pending.push({ReadyAsset::kTexture, key, key});
    }
    m_async->pendingCV.notify_one();
}

// ═══════════════════════════════════════════════════════════════════════════
// Async: queryMesh / queryTexture / isLoading / pendingCount
// ═══════════════════════════════════════════════════════════════════════════

uint32_t AssetService::queryMesh(const char* cookedPath) const {
    if (!m_async || !cookedPath) return 0;
    std::string key = resolvePath(cookedPath);
    std::lock_guard<std::mutex> lk(m_loadedMtx);
    auto it = m_loadedMeshes.find(key);
    if (it == m_loadedMeshes.end()) return 0;
    it->second.lastUse = ++m_useClock;   // a query IS a use (LRU)
    return it->second.h.id;
}

uint32_t AssetService::queryTexture(const char* cookedPath) const {
    if (!m_async || !cookedPath) return 0;
    std::string key = resolvePath(cookedPath);
    std::lock_guard<std::mutex> lk(m_loadedMtx);
    auto it = m_async->loadedTextures.find(key);
    return (it != m_async->loadedTextures.end()) ? it->second.id : 0;
}

void AssetService::setTextureBudget(uint64_t bytes) {
    m_texCache.setBudget(static_cast<size_t>(bytes));
}
uint64_t AssetService::textureBudget() const {
    return static_cast<uint64_t>(m_texCache.budget());
}

size_t AssetService::evictTexturesOverBudget() {
    // No pre-check needed, unlike the mesh sweep: evictOverBudget's first line
    // is `budget == 0 || liveBytes <= budget`, which is O(1). The mesh path
    // needed a guard because ITS expensive part — walking every world to build
    // an in-use set — happened before the cache was consulted (BUG-0047). There
    // is no such set here; the refcount IS the in-use answer.
    return m_texCache.evictOverBudget();
}

void AssetService::setResidencyBudget(uint64_t bytes) {
    m_residencyBudget = bytes;
}

uint64_t AssetService::residentBytes() const {
    if (!m_async) return 0;
    std::lock_guard<std::mutex> lk(m_loadedMtx);
    uint64_t sum = 0;
    for (const auto& [k, e] : m_loadedMeshes) sum += e.bytes;
    return sum;
}

// The same two preconditions evictOverBudget checks, asked BEFORE the caller
// pays to build `inUse`. Kept adjacent to it deliberately: these two must agree,
// and a guard that drifts from the thing it guards is worse than no guard —
// it would skip sweeps that were needed.
bool AssetService::residencySweepNeeded() const {
    if (!m_async || m_residencyBudget == 0) return false;
    std::lock_guard<std::mutex> lk(m_loadedMtx);
    uint64_t total = 0;
    for (const auto& [k, e] : m_loadedMeshes) total += e.bytes;
    return total > m_residencyBudget;
}

size_t AssetService::evictOverBudget(const std::unordered_set<uint32_t>& inUse) {
    if (!m_async || m_residencyBudget == 0) return 0;

    // Collect eviction candidates under the lock; destroy registry entries
    // OUTSIDE it (Mesh dtors issue gpu::destroy — keep lock scopes tight).
    // The LOD levels ride along, and they have to: `bytes` INCLUDES them, so an
    // eviction that freed only level 0 credited itself with reclaiming memory it
    // left resident — the budget total never came down and the level buffers
    // leaked for the life of the process.
    struct Victim { std::string key; MeshHandle h; uint64_t bytes;
                    std::vector<MeshHandle> lods; };
    std::vector<Victim> victims;
    {
        std::lock_guard<std::mutex> lk(m_loadedMtx);
        uint64_t total = 0;
        for (const auto& [k, e] : m_loadedMeshes) total += e.bytes;
        if (total <= m_residencyBudget) return 0;

        // LRU order: oldest stamp first.
        std::vector<const std::pair<const std::string,
                                    AssetService::MeshResidency>*> byAge;
        byAge.reserve(m_loadedMeshes.size());
        for (const auto& kv : m_loadedMeshes) byAge.push_back(&kv);
        std::sort(byAge.begin(), byAge.end(),
                  [](auto* a, auto* b) {
                      return a->second.lastUse < b->second.lastUse;
                  });

        for (auto* kv : byAge) {
            if (total <= m_residencyBudget) break;
            // A live MeshRenderer still points at this handle — evicting
            // would yank the mesh out from under the renderer. Skip; it
            // ages out naturally once nothing references it.
            // A live MeshRenderer OR a live LodMesh level still points at this
            // entry. The caller collects both (EngineRuntime::frame) — and it
            // must, because after LOD selection the RenderItem the pipeline
            // dereferences is a LEVEL, not level 0. Evicting a level whose
            // parent is idle-but-referenced would hand the GPU a destroyed buffer.
            //
            // MeshResidency::refs is deliberately NOT consulted. It counts
            // load/unload pairs and every entry here has refs >= 1 by
            // construction, so gating on it would evict nothing, ever. A mesh is
            // referenced by components this cache cannot see, which is why the
            // caller's ECS scan is the liveness answer — and why textures, whose
            // refcount IS complete, need no scan at all.
            if (inUse.count(kv->second.h.id)) continue;
            bool levelInUse = false;
            for (MeshHandle lh : kv->second.lods)
                if (inUse.count(lh.id)) { levelInUse = true; break; }
            if (levelInUse) continue;
            victims.push_back({kv->first, kv->second.h, kv->second.bytes,
                               kv->second.lods});
            total -= kv->second.bytes;
        }
        // RELEASE THE TEXTURE REFERENCES TOO — this is the other path a mesh
        // entry dies on, and the one that runs without anyone calling unload.
        // unloadMesh got this and eviction did not, so an evicted mesh left its
        // textures pinned at refs > 0 forever: the texture budget would then
        // reclaim nothing, which is the exact failure the mesh half was fixed
        // for. Same lock-safety note as there — release() only decrements and
        // never re-enters this lock through the cache's destroyer.
        for (const auto& v : victims) {
            auto it = m_loadedMeshes.find(v.key);
            if (it == m_loadedMeshes.end()) continue;
            for (const std::string& k : it->second.textureKeys)
                m_texCache.release(k);
            m_loadedMeshes.erase(it);
        }
    }

    for (const auto& v : victims) {
        m_meshes.removeMesh(v.h);           // frees GPU buffers (Mesh dtor)
        for (MeshHandle lh : v.lods) m_meshes.removeMesh(lh);
        LOG_INFO("AssetService", "Evicted LRU mesh: %s (%.2f MB, %zu LOD level(s))"
                 " — reloads on next request", v.key.c_str(),
                 v.bytes / (1024.0 * 1024.0), v.lods.size());
    }
    return victims.size();
}

bool AssetService::isLoading(const char* cookedPath) const {
    if (!m_async || !cookedPath) return false;
    std::string key = resolvePath(cookedPath);
    std::lock_guard<std::mutex> lk(m_async->pendingMtx);
    return m_async->inFlight.count(key) > 0;
}

bool AssetService::loadFailed(const char* cookedPath) const {
    if (!m_async || !cookedPath) return false;
    std::string key = resolvePath(cookedPath);
    std::lock_guard<std::mutex> lk(m_loadedMtx);
    return m_async->failedKeys.count(key) > 0;
}

int AssetService::pendingCount() const {
    if (!m_async) return 0;
    std::lock_guard<std::mutex> lk(m_async->pendingMtx);
    // inFlight tracks every key from enqueue to drain — pending is a subset.
    return static_cast<int>(m_async->inFlight.size());
}

// ═══════════════════════════════════════════════════════════════════════════
// Async: drainUploads — main thread only
// ═══════════════════════════════════════════════════════════════════════════
//
// Pops ONE completed result from the ready queue, creates GPU handles
// (O(microseconds) — no memcpy, data already staged), registers
// in the runtime registries, and stores in the loaded cache for queryMesh/
// queryTexture. Returns true if an asset was processed.

bool AssetService::drainUploads() {
    if (!m_async) return false;

    ReadyAsset item;
    {
        std::lock_guard<std::mutex> lk(m_async->readyMtx);
        if (m_async->ready.empty()) return false;
        item = std::move(m_async->ready.front());
        m_async->ready.pop();
    }

    // Remove from in-flight regardless of success/failure
    {
        std::lock_guard<std::mutex> lk(m_async->pendingMtx);
        m_async->inFlight.erase(item.key);
    }

    if (!item.success) {
        LOG_ERROR("AssetService", "Async load failed: %s — %s",
                  item.key.c_str(), item.error.c_str());
        { std::lock_guard<std::mutex> lk(m_loadedMtx);
          m_async->failedKeys.insert(item.key); }   // pollers must see this
        return true; // consumed an item even on failure
    }

    if (item.type == ReadyAsset::kMesh) {
        // ── Finalize mesh ───────────────────────────────────────────
        gpu::VertexBufferHandle vbh = gpu::createVertexBuffer(
            item.vertexMem, item.vertexFlags);
        gpu::IndexBufferHandle  ibh = (item.indexStride == 4)
            ? gpu::createIndexBuffer(item.indexMem, gpu::IndexFormat::U32)
            : gpu::createIndexBuffer(item.indexMem, gpu::IndexFormat::U16);

        if (!vbh.valid() || !ibh.valid()) {
            gpu::destroy(vbh);
            gpu::destroy(ibh);
            LOG_ERROR("AssetService", "Async GPU buffer creation failed: %s",
                      item.key.c_str());
            { std::lock_guard<std::mutex> lk(m_loadedMtx);
              m_async->failedKeys.insert(item.key); }
            return true;
        }

        Mesh mesh(vbh, ibh, item.indexCount);
        mesh.boundsMin  = {item.boundsMin[0], item.boundsMin[1], item.boundsMin[2]};
        mesh.boundsMax  = {item.boundsMax[0], item.boundsMax[1], item.boundsMax[2]};
        mesh.sourcePath = item.sourcePath;

        // Finalize materials
        std::vector<MaterialHandle> matHandles;
        // Resolves materials the worker deliberately did NOT stage (see the
        // staging comment): a null `mem` with a non-empty name means "another
        // material in this mesh already uploaded this file" — share its handle
        // instead of uploading a second copy. Populated in the same order the
        // worker staged, so the first user is always seen first.
        std::unordered_map<std::string, TextureHandle> texByName;

        for (auto& mg : item.materials) {
            // Texture resolution is unchanged — including the dedup that lets a
            // material share an image another material in the same mesh already
            // uploaded. Only the SHAPE of the result changed.
            TextureHandle base, norm;

            if (mg.baseColor.mem) {
                auto th = createTexFromGPU(mg.baseColor);   // format-aware
                if (th.valid()) {
                    base = m_textures.addTexture(
                        Texture(th, mg.baseColor.w, mg.baseColor.h));
                    if (!mg.baseColorName.empty())
                        texByName[mg.baseColorName] = base;
                }
            } else if (!mg.baseColorName.empty()) {
                auto it = texByName.find(mg.baseColorName);
                if (it != texByName.end()) base = it->second;
                // A miss means the FIRST user failed to load; leaving the
                // handle invalid falls back to the white texture, which is
                // the same behaviour as before.
            }

            if (mg.normalMap.mem) {
                auto th = createTexFromGPU(mg.normalMap);
                if (th.valid()) {
                    norm = m_textures.addTexture(
                        Texture(th, mg.normalMap.w, mg.normalMap.h));
                    if (!mg.normalMapName.empty())
                        texByName[mg.normalMapName] = norm;
                }
            } else if (!mg.normalMapName.empty()) {
                auto it = texByName.find(mg.normalMapName);
                if (it != texByName.end()) norm = it->second;
            }

            Material mat = Material::standard(mg.baseColorFactor, mg.roughness,
                                              mg.metallic, base, norm);
            mat.baseColorName = mg.baseColorName;
            mat.normalMapName = mg.normalMapName;
            matHandles.push_back(m_materials.addMaterial(std::move(mat)));
        }

        if (!matHandles.empty()) {             // the first submesh's material (see loadMesh)
            const uint32_t first = item.submeshes.empty() ? 0u : item.submeshes[0].materialIndex;
            mesh.material = matHandles[first < matHandles.size() ? first : 0u];
        }

        for (auto& sub : item.submeshes) {
            SubmeshRange range;
            range.indexOffset = sub.indexOffset;
            range.indexCount  = sub.indexCount;
            range.material    = (sub.materialIndex < matHandles.size())
                ? matHandles[sub.materialIndex] : mesh.material;
            mesh.submeshes.push_back(range);
        }

        MeshHandle h = m_meshes.addMesh(std::move(mesh));
        if (!h.valid()) {   // the registry is full, and said so (WO-115): as a failed upload
            for (MaterialHandle mh : matHandles) m_materials.removeMaterial(mh);
            return true;
        }
        {
            // Residency bookkeeping: GPU-side byte cost + fresh LRU stamp.
            // (the backend releases the staging blob at frame end — reading the
            // sizes here, microseconds after handle creation, is safe.)
            const uint64_t bytes =
                gpu::blobSize(item.vertexMem) + gpu::blobSize(item.indexMem);
            std::lock_guard<std::mutex> lk(m_loadedMtx);
            m_loadedMeshes[item.key] =
                {h, bytes, ++m_useClock};
        }
        LOG_SUCCESS("AssetService", "Async mesh ready: %s (handle=%u)",
                    item.key.c_str(), h.id);

    } else {
        // ── Finalize texture ────────────────────────────────────────
        gpu::TextureHandle th = createTexFromGPU(item.texData);

        if (!th.valid()) {
            LOG_ERROR("AssetService", "Async GPU texture creation failed: %s",
                      item.key.c_str());
            return true;
        }

        Texture tex(th, item.texData.w, item.texData.h);
        TextureHandle handle = m_textures.addTexture(std::move(tex));
        {
            std::lock_guard<std::mutex> lk(m_loadedMtx);
            m_async->loadedTextures[item.key] = handle;
        }
        LOG_SUCCESS("AssetService", "Async texture ready: %s (%ux%u, handle=%u)",
                    item.key.c_str(), item.texData.w, item.texData.h, handle.id);
    }

    return true;
}
