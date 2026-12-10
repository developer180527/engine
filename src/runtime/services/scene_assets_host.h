#pragma once
// ── scene_assets_host — the runtime's SceneAssets (WO-047) ────────────────────
//
// src/scene describes what a scene needs through SceneAssets and never includes
// the runtime; this is where the runtime answers, from its own services. Either
// service may be null (a tool with no async loader, a test): the matching hooks
// are left empty and the serializers take their fallbacks.
#include "runtime/services/asset_service.h"
#include "runtime/services/async_loader.h"
#include "scene/scene_assets.h"

inline SceneAssets sceneAssetsFor(AssetService* service, AsyncLoader* loader) {
    SceneAssets a;
    if (service) {
        a.loadCookedMesh = [service](const char* path, std::vector<MeshHandle>* lods,
                                     StreamedMesh* skin) {
            AssetService::MeshLods l;
            AssetService::MeshSkin s;
            const MeshHandle h = service->loadMesh(path, skin ? &s : nullptr,
                                                   lods ? &l : nullptr);
            if (lods) *lods = std::move(l.levels);
            if (skin) { skin->mesh = h; skin->skeleton = s.skeleton; skin->clips = std::move(s.clips); }
            return h;
        };
        a.loadMaterial = [service](const char* name) { return service->loadMaterialAsset(name); };
        a.materialName = [service](MaterialHandle h) { return service->materialNameOf(h); };
    }
    if (loader && service && !service->uploads())
        // Behind the renderer contract (AssetService::setUploads): the loader
        // would upload into the renderer's device, and record the source file,
        // whose bytes the renderer cannot draw. The cooked file instead,
        // loaded now as the C API's scene load does; a source not cooked is
        // Failed at once, as with no cooker (cook-request.md). The loader's
        // worker gets no job here, so this lookup is the registry's one reader.
        a.streamMesh = [loader, service](const std::string& path, const std::string&,
                                         std::function<void(const StreamedMesh&)> done) {
            const std::filesystem::path cooked = loader->cookedPathFor(path);
            if (cooked.empty()) {
                done({{}, {}, {}, "not cooked: " + path + " (this build has no cooker; run engine_cook)"});
                return;
            }
            AssetService::MeshSkin s;
            const MeshHandle h = service->loadMesh(cooked.string().c_str(), &s);
            done({h, s.skeleton, std::move(s.clips), h.valid() ? std::string{} : "the cooked mesh did not load: " + path});
        };
    else if (loader)
        a.streamMesh = [loader](const std::string& path, const std::string& label,
                                std::function<void(const StreamedMesh&)> done) {
            loader->load(path, label, [done = std::move(done)](const AsyncLoadResult& r, const std::string&) {
                done({r.mesh, r.skeleton, r.clips, r.error});
            });
        };
    return a;
}
