// ── AsyncLoader — GPU UPLOAD (main thread only) ──────────────────────────────
// One of AsyncLoader's three TUs (loader.cpp queue/lifecycle, parse.cpp CPU
// import). drainOne() is the ONLY place this subsystem creates GPU handles:
// all data was pre-copied by the worker, so handle creation is
// O(microseconds) command submission — no memcpy, no stall.
#include "runtime/services/async_loader.h"
#include "runtime/services/async_loader/loader_internal.h"
#include "core/logger.h"
#include "render/mesh.h"
#include "render/vertex.h"
#include "render/texture.h"
#include "render/material.h"

#include "render/gpu.h"

#include <cstring>

using asyncldr::normalizeKey;

// A final failure: every callback waiting on this path hears it, with the
// reason, and the path is Failed. Logged once per path, not once per retry.
void AsyncLoader::finishFailed(UploadRequest& req) {
    const std::string key = normalizeKey(req.asset.path);
    { std::lock_guard<std::mutex> lk(m_pendingMtx);
      m_inFlight.erase(key); }
    if (m_failed.insert(key).second)
        LOG_ERROR("Loader", "%s", req.asset.error.c_str());
    AsyncLoadResult failResult{};
    failResult.error = req.asset.error;
    if (req.cb) req.cb(failResult, req.asset.name);
    // Drain waiters with the same result so they don't block forever
    std::vector<OnLoaded> failWaiters;
    {
        std::lock_guard<std::mutex> lk(m_pendingMtx);
        auto it = m_waiters.find(key);
        if (it != m_waiters.end()) {
            failWaiters = std::move(it->second);
            m_waiters.erase(it);
        }
    }
    for (auto& w : failWaiters) if (w) w(failResult, req.asset.name);
}

bool AsyncLoader::drainOne(AssetStorage& storage) {
    // Parked (not-yet-cooked) requests go back to the worker every
    // kRetryDrains calls; it is the only thread that reads the registry.
    if (++m_drainsSinceRetry >= kRetryDrains) retryParked();

    UploadRequest req;
    {
        std::lock_guard<std::mutex> lk(m_readyMtx);
        if (m_ready.empty()) return false;
        req = std::move(m_ready.front());
        m_ready.pop();
    }

    const std::string key = normalizeKey(req.asset.path);

    if (req.asset.outcome == LoadedAsset::Outcome::NotCooked) { park(req); return true; }
    if (!req.asset.success) { finishFailed(req); return true; }

    // Upload materials (handle creation only — data already staged)
    std::vector<MaterialHandle> matHandles(req.asset.materials.size());
    for (size_t i = 0; i < req.asset.materials.size(); ++i) {
        MaterialGPUData& mg = req.asset.materials[i];
        // Format-aware creates: BC7/BC5 blocks + pre-built mips upload
        // exactly as cooked, the parsed bytes handed over (no copy).
        auto createTex = [](TextureGPUData& t) {
            return gpu::createTexture2D(t.w, t.h, (uint16_t)t.mips, t.format,
                                        t.srgb ? gpu::ColourSpace::Srgb : gpu::ColourSpace::Linear,
                                        gpu::adopt(std::move(t.pixels)));
        };
        TextureHandle base, norm;
        if (!mg.baseColorTexture.pixels.empty()) {
            gpu::TextureHandle th = createTex(mg.baseColorTexture);
            if (th.valid()) {
                Texture tex; tex.handle = th;
                base = storage.textures.addTexture(std::move(tex));
            }
        }
        if (!mg.normalMapTexture.pixels.empty()) {
            gpu::TextureHandle th = createTex(mg.normalMapTexture);
            if (th.valid()) {
                Texture tex; tex.handle = th;
                norm = storage.textures.addTexture(std::move(tex));
            }
        }
        // mg.roughness / mg.metallic are carried here but were NEVER APPLIED:
        // this path only ever memcpy'd baseColorFactor, so the material kept the
        // struct defaults. (It was the source-import path's upload until WO-018;
        // it now uploads only cooked content, and still drops these.)
        //
        // That the cooked values are dropped on this path looks like a real
        // defect and is recorded as one (BUG-0013) rather than fixed in passing
        // — it needs its own before/after on real content.
        Material mat = Material::standard(mg.baseColorFactor,
                                          Material::kStdDefaultRoughness,
                                          Material::kStdDefaultMetallic,
                                          base, norm);
        mat.baseColorName = mg.baseColorName;
        mat.normalMapName = mg.normalMapName;
        matHandles[i] = storage.materials.addMaterial(std::move(mat));
    }

    // Upload meshes (handle creation only — data already staged)
    MeshHandle firstHandle{};
    for (MeshGPUData& mg : req.asset.meshes) {
        if (mg.vertexBytes.empty() || mg.indexBytes.empty() || !gpu::deviceAvailable()) {
            LOG_ERROR("Loader", "Skipping mesh with no GPU buffers to make: %s",
                      req.asset.name.c_str());
            continue;
        }
        // The vertex layout the cook wrote; the parsed bytes handed over.
        gpu::VertexBufferHandle vbh = gpu::createVertexBuffer(
            gpu::adopt(std::move(mg.vertexBytes)), mg.vertexFlags);

        gpu::IndexBufferHandle ibh = gpu::createIndexBuffer(
            gpu::adopt(std::move(mg.indexBytes)),
            mg.use32 ? gpu::IndexFormat::U32 : gpu::IndexFormat::U16);

        Mesh mesh(vbh, ibh, mg.indexCount);
        mesh.doubleSided = mg.doubleSided;
        if (mg.hasBounds) {
            mesh.boundsMin = {mg.boundsMin[0], mg.boundsMin[1], mg.boundsMin[2]};
            mesh.boundsMax = {mg.boundsMax[0], mg.boundsMax[1], mg.boundsMax[2]};
        }
        if (mg.matIndex < matHandles.size())
            mesh.material = matHandles[mg.matIndex];

        mesh.sourcePath = req.asset.path;
        // Wire submesh ranges for multi-draw rendering
        for (const auto& sr : mg.subRanges) {
            SubmeshRange range;
            range.indexOffset = sr.indexOffset;
            range.indexCount  = sr.indexCount;
            range.material    = sr.matIndex < matHandles.size()
                                ? matHandles[sr.matIndex] : mesh.material;
            range.boneMapOffset = sr.boneMapOffset;
            range.boneMapCount  = sr.boneMapCount;
            mesh.submeshes.push_back(range);
        }
        mesh.boneMap = mg.boneMap;
        MeshHandle h = storage.meshes.addMesh(std::move(mesh));
        if (!firstHandle.valid()) firstHandle = h;
    }

    // ── Register skeleton + clips (main-thread registry operations) ───────
    AsyncLoadResult result;
    result.mesh = firstHandle;

    if (req.asset.hasSkeleton && storage.skeletons) {
        result.skeleton = storage.skeletons->add(
            Skeleton(req.asset.skeleton));   // copy into registry
        for (auto& clip : req.asset.animClips) {
            if (storage.clips)
                result.clips.push_back(storage.clips->add(std::move(clip)));
        }
    }

    LOG_SUCCESS("Loader", "Uploaded: %s (handle %u)%s",
                req.asset.name.c_str(), firstHandle.id,
                result.skeleton.valid() ? " [skinned]" : "");

    {
        std::lock_guard<std::mutex> lk(m_loadedMtx);
        m_loadedResults[key] = result;
    }

    if (req.cb) req.cb(result, req.asset.name);
    // Drain any callbacks that queued while this path was in-flight
    std::vector<OnLoaded> waiters;
    {
        std::lock_guard<std::mutex> lk(m_pendingMtx);
        auto it = m_waiters.find(key);
        if (it != m_waiters.end()) {
            waiters = std::move(it->second);
            m_waiters.erase(it);
        }
        m_inFlight.erase(key);                          // clear in-flight on success
    }
    for (auto& w : waiters)
        if (w) w(result, req.asset.name);
    return true;
}
