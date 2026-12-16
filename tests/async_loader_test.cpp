// ── async_loader_test — path-key consistency gauntlet (audit C.4) ───────────
// Regression for the half-normalized cache keying: load() keyed its maps by
// normalizeKey(path) but the completion handler stored/looked up the RAW
// path. Consequences on any backslash-bearing path (Windows, mixed callers):
//   - the loaded-results cache never hit → every load() reprocessed the file
//   - waiter callbacks queued under the normalized key were never found by
//     completion → a second caller waited forever
//   - isLoading()/isLoaded()/unload() answered against the wrong key
// POSIX trick: a literal '\' is a valid filename character here, so a file
// named "tri\angle.obj" gives us a raw path that works for fs access while
// normalizeKey() maps it to a different string — exactly the Windows split.
// Runs headless on bgfx Noop (drainOne creates real buffer handles).
//
// Since WO-018 the loader reads COOKED content only, so §2 cooks its fixture
// with the real MeshCooker first (this test links the cook stack for that;
// the loader itself does not). §1's missing file is "not cooked", and with no
// cooker set that is a failure, which is still the waiter path under test.
#include <cmath>
#include <cstdio>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <thread>

#include "gpu_test_device.h"
#include "render/gpu_backend.h"

#include "runtime/services/async_loader.h"
#include "runtime/services/asset_service.h"
#include "runtime/services/scene_assets_host.h"
#include "render/mesh.h"
#include "core/jobs/jobs.h"
#include "assets/asset_storage.h"
#include "assets/cookers/mesh/mesh_cooker.h"
#include "animation/clip_registry.h"
#include "animation/skeleton_registry.h"
#include "gltf_writer.h"
#include "import_contract.h"
#include <assetlib/asset_registry.h>
#include <assetlib/cook_pipeline.h>

namespace fs = std::filesystem;
namespace { int g_failures = 0; }
#define CHECK(cond, ...) do {                                       \
    if (!(cond)) { std::printf("  FAIL  " __VA_ARGS__);            \
                   std::printf("  (%s:%d)\n", __FILE__, __LINE__); \
                   ++g_failures; }                                  \
    else { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); } \
} while (0)

// Pump the main-thread drain until one asset completes (worker is async).
static bool pumpUntilDrained(AsyncLoader& l, AssetStorage& s, int budgetMs = 15000) {
    auto t0 = std::chrono::steady_clock::now();
    while (std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now() - t0).count() < budgetMs) {
        if (l.drainOne(s)) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return false;
}

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("async_loader_test: path-key consistency gauntlet\n");

    if (!initTestDevice()) return 1;
    jobs::init();

    {
        AssetRegistry    meshes;
        TextureRegistry  textures;
        MaterialRegistry materials;
        AssetStorage storage{meshes, textures, materials};
        AsyncLoader loader;

        // ── 1. Failure path: waiter under a backslash-bearing path ────────
        // (No registry, no cooker: the answer is Failed, "not cooked".)
        // Two callers request the same (missing) asset; the second lands in
        // m_waiters under the normalized key. Pre-fix, completion looked the
        // waiters up under the raw key → cb2 never fired.
        const std::string missing = "no_dir\\no_such_file.obj";
        int cb1 = 0, cb2 = 0;
        loader.load(missing, "m1",
                    [&](const AsyncLoadResult&, const std::string&) { ++cb1; });
        CHECK(loader.isLoading(missing),
              "isLoading() answers true for the raw in-flight path");
        loader.load(missing, "m2",
                    [&](const AsyncLoadResult&, const std::string&) { ++cb2; });

        CHECK(pumpUntilDrained(loader, storage), "failed load drains");
        CHECK(cb1 == 1, "primary callback fired on failure (%d)", cb1);
        CHECK(cb2 == 1, "WAITER callback fired on failure (%d) — the drop bug", cb2);
        CHECK(!loader.isLoading(missing), "in-flight cleared after failure");

        // ── 2. Success path: cache round-trip across separators ──────────
        const fs::path proj = fs::temp_directory_path() / "engine_asyncldr_test";
        fs::remove_all(proj);
        const fs::path dir = proj / "assets";
        fs::create_directories(dir);

        // ── Getting a '\' into the path ─────────────────────────────────────
        // The RAW path must contain a backslash and its normalized twin must
        // not, so normalizeKey's round-trip is exercised. Since WO-018 the
        // loader never opens the SOURCE file (it reads the cooked file the
        // registry names), so the raw path only has to reach the registry:
        // "<root>/assets\tri.obj" is what a Windows caller hands over, and the
        // registry normalizes what it is asked.
        //
        // This used to create a POSIX file literally NAMED "tri\angle.obj" so
        // the source parse could open it. The registry cannot find such a file
        // by any spelling (it stores the '\', and normalizes a query's '\' to
        // '/'), so with a cook in between that fixture could never load.
        const fs::path triFile = dir / "tri.obj";
        {
            std::ofstream f(triFile);
            f << "v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n";
        }
#if defined(_WIN32)
        const std::string raw = triFile.string();                 // native '\'
#else
        const std::string raw = proj.string() + "/assets\\tri.obj";
#endif

        // Cook it, as the editor's CookService would have (WO-018).
        assetlib::AssetRegistry reg;
        CHECK(reg.open(proj / ".cache" / "registry.db"), "a project registry");
        reg.scan(dir, proj);
        {
            assetlib::CookPipeline pipe(reg, proj, proj / ".cache");
            pipe.registerCooker(std::make_unique<MeshCooker>());
            pipe.cookAll();
        }
        loader.setRegistry(&reg);
        loader.setProjectRoot(proj);
        CHECK(loader.hasCooked(raw), "the fixture cooked (and the registry finds it by the raw path)");

        // Counted: the drain hands the parsed bytes over (gpu::adopt), never a
        // copy staged on the worker that a load not drained would strand.
        static int copies = 0, adopted = 0;
        static gpu::Backend counting = gpu::bgfxBackend();
        counting.copy = [](const void* d, uint32_t n) { ++copies; return gpu::bgfxBackend().copy(d, n); };
        counting.adopt = [](void* d, uint32_t n, gpu::ReleaseFn r, void* u) {
            ++adopted;
            return gpu::bgfxBackend().adopt(d, n, r, u);
        };
        gpu::install(&counting);
        int okCount = 0;
        AsyncLoadResult loaded;
        loader.load(raw, "tri",
                    [&](const AsyncLoadResult& r, const std::string&) { ++okCount; loaded = r; });
        CHECK(pumpUntilDrained(loader, storage), "obj load drains");
        CHECK(okCount == 1, "load callback fired (%d)", okCount);
        const Mesh* m = storage.meshes.getMesh(loaded.mesh);
        CHECK(m && m->valid() && copies == 0 && adopted == 2,
              "its buffers made from the parsed bytes, handed over (%d) and none copied (%d)", adopted, copies);
        gpu::install(&gpu::bgfxBackend());
        CHECK(loader.isLoaded(raw), "isLoaded() true for the raw path");

        std::string fwd = raw;                              // forward-slash twin
        std::replace(fwd.begin(), fwd.end(), '\\', '/');
        CHECK(loader.isLoaded(fwd), "isLoaded() true for the normalized twin");

        // The cache-defeat check: a repeat load() must be served from cache
        // SYNCHRONOUSLY. Pre-fix (stored raw, looked up normalized) this
        // missed and re-dispatched the whole worker parse.
        int cachedCount = 0;
        loader.load(raw, "tri2",
                    [&](const AsyncLoadResult&, const std::string&) { ++cachedCount; });
        CHECK(cachedCount == 1,
              "repeat load served from cache synchronously (%d) — the defeat bug",
              cachedCount);

        // unload() must speak the same key dialect as everything else.
        loader.unload(fwd);                                 // normalized twin
        CHECK(!loader.isLoaded(raw), "unload(normalized) evicts the raw key too");

        reg.close();
        fs::remove_all(proj);
    }   // loader + registries die while bgfx is alive

    // ── 3. A cooked skinned glTF loads WITH its skeleton and clips (BUG-0066) ─
    // The editor spawned every .glb through the runtime glTF importer, which
    // reads static geometry only: a cooked, skinned character had no skeleton,
    // no Animator, and could not animate. The fix routes a glTF to this
    // loader's cooked path when hasCooked() says there is one. This pins both
    // halves the fix relies on: hasCooked() answers truthfully before and after
    // the cook, and the cooked path carries the skeleton and the clip.
    {
        const fs::path root = fs::temp_directory_path() / "engine_asyncldr_skinned";
        fs::remove_all(root);
        fs::create_directories(root / "assets");
        const fs::path src = root / "assets" / "column.gltf";
        { std::ofstream(src) << gltfw::write(impcontract::expected(impcontract::Case::SkinnedColumn)); }
        assetlib::AssetRegistry reg;
        CHECK(reg.open(root / ".cache" / "registry.db"), "a project registry");
        reg.scan(root / "assets", root);

        AsyncLoader loader;
        loader.setRegistry(&reg);
        loader.setProjectRoot(root);
        CHECK(!loader.hasCooked(src.string()), "before the cook, hasCooked() is false");

        assetlib::CookPipeline pipe(reg, root, root / ".cache");
        pipe.registerCooker(std::make_unique<MeshCooker>());
        pipe.cookAll();
        CHECK(loader.hasCooked(src.string()), "after the cook, hasCooked() is true");

        AssetRegistry meshes; TextureRegistry textures; MaterialRegistry materials;
        SkeletonRegistry skeletons; AnimClipRegistry clips;
        AssetStorage storage{meshes, textures, materials, &skeletons, &clips};
        AsyncLoadResult got; bool done = false;
        loader.load(src.string(), "column", [&](const AsyncLoadResult& r, const std::string&) { got = r; done = true; });
        for (int i = 0; i < 5000 && !done; ++i) { loader.drainOne(storage); std::this_thread::sleep_for(std::chrono::milliseconds(2)); }
        CHECK(done && got.mesh.valid() && got.skeleton.valid() && got.clips.size() == 1,
              "the cooked load returns the mesh, its skeleton and its clip (skeleton %d, %zu clip(s))",
              got.skeleton.valid(), got.clips.size());

        // ── 4. Uploads off (a renderer behind the contract, WO-099): a streamed
        // mesh is the cooked file's, loaded through AssetService with no buffers
        // of the engine's, skin included, and names that file, not the source.
        {
            AssetRegistry m2; TextureRegistry t2; MaterialRegistry mat2;
            SkeletonRegistry sk2; AnimClipRegistry cl2;
            AssetService service(AssetService::Config{m2, t2, mat2, nullptr, {}, &sk2, &cl2});
            service.setUploads(false);
            const SceneAssets a = sceneAssetsFor(&service, &loader);
            StreamedMesh sm; bool called = false;
            a.streamMesh(src.string(), "column", [&](const StreamedMesh& r) { sm = r; called = true; });
            const Mesh* rec = m2.meshRecord(sm.mesh);
            CHECK(called && rec && !rec->vbh.valid() && !rec->ibh.valid() && rec->hasBounds(),
                  "uploads off: the mesh at once, no buffers, its bounds (%s)", sm.error.c_str());
            CHECK(rec && fs::path(rec->sourcePath) == loader.cookedPathFor(src.string()),
                  "it names the cooked file, whose bytes the renderer reads");
            CHECK(sm.skeleton.valid() && sm.clips.size() == 1, "its skeleton and clip");
            bool missing = false;
            a.streamMesh((root / "assets" / "nope.gltf").string(), "nope",
                         [&](const StreamedMesh& r) { missing = !r.mesh.valid() && !r.error.empty(); });
            CHECK(missing, "a source not cooked: no mesh, and why");
        }
        // Close the registry first: Windows cannot delete registry.db while it
        // is open, and the throwing remove_all terminated a test that had passed
        // (0xc0000409, Windows CI, WO-038). Cleanup cannot fail the test.
        reg.close();
        { std::error_code ec; fs::remove_all(root, ec); }
    }

    // ── 5. One cooked material, one look (WO-158, BUG-0013) ──────────────────
    // A cooked material reaches the engine by three paths: AssetService's sync
    // load (cooked::buildMesh), its async drain, and this loader. The loader's
    // upload built the material with the default roughness and metallic, so the
    // same mesh was matte or shiny by who loaded it. One glTF, cooked with values
    // far from the defaults, loaded all three ways: each must read them.
    {
        const fs::path root = fs::temp_directory_path() / "engine_asyncldr_material";
        fs::remove_all(root);
        fs::create_directories(root / "assets");
        const fs::path src = root / "assets" / "tri.gltf";
        constexpr float kR = 0.25f, kM = 0.8f;   // the defaults are 0.7 and 0
        {
            auto scene = impcontract::expected(impcontract::Case::UnitTriangle);
            CHECK(!scene.materials.empty(), "the fixture has a material");
            for (auto& m : scene.materials) { m.roughness = kR; m.metallic = kM; }
            std::ofstream(src) << gltfw::write(scene);
        }
        assetlib::AssetRegistry reg;
        CHECK(reg.open(root / ".cache" / "registry.db"), "a project registry");
        reg.scan(root / "assets", root);
        assetlib::CookPipeline pipe(reg, root, root / ".cache");
        pipe.registerCooker(std::make_unique<MeshCooker>());
        pipe.cookAll();

        AsyncLoader loader;
        loader.setRegistry(&reg);
        loader.setProjectRoot(root);
        const std::string cooked = loader.cookedPathFor(src.string()).string();

        // The params block's roughness and metallic of a mesh's material.
        auto params = [](const AssetRegistry& meshes, const MaterialRegistry& mats, MeshHandle h,
                         float& r, float& m) {
            const Mesh* rec = meshes.meshRecord(h);
            const Material* mat = rec ? mats.getMaterial(rec->material) : nullptr;
            const float* p = mat ? mat->block(Material::kStdParamsBlock, 4) : nullptr;
            if (!p) return false;
            r = p[Material::kStdRoughness]; m = p[Material::kStdMetallic];
            return true;
        };
        auto near = [](float a, float b) { return std::fabs(a - b) < 1e-4f; };

        {   // the AsyncLoader
            AssetRegistry meshes; TextureRegistry textures; MaterialRegistry materials;
            AssetStorage storage{meshes, textures, materials, nullptr, nullptr};
            AsyncLoadResult got; bool done = false;
            loader.load(src.string(), "tri", [&](const AsyncLoadResult& r, const std::string&) { got = r; done = true; });
            for (int i = 0; i < 5000 && !done; ++i) { loader.drainOne(storage); std::this_thread::sleep_for(std::chrono::milliseconds(2)); }
            float r = -1, m = -1;
            CHECK(done && params(meshes, materials, got.mesh, r, m) && near(r, kR) && near(m, kM),
                  "the AsyncLoader keeps the cooked roughness and metallic (%.3f, %.3f)", r, m);
        }
        {   // AssetService's sync load: cooked::buildMesh
            AssetRegistry meshes; TextureRegistry textures; MaterialRegistry materials;
            AssetService service(AssetService::Config{meshes, textures, materials, nullptr, {}, nullptr, nullptr});
            const MeshHandle h = service.loadMesh(cooked.c_str());
            float r = -1, m = -1;
            CHECK(params(meshes, materials, h, r, m) && near(r, kR) && near(m, kM),
                  "AssetService's load keeps them (%.3f, %.3f)", r, m);
        }
        {   // AssetService's async drain
            AssetRegistry meshes; TextureRegistry textures; MaterialRegistry materials;
            AssetService service(AssetService::Config{meshes, textures, materials, nullptr, {}, nullptr, nullptr});
            service.loadMeshAsync(cooked.c_str());
            uint32_t id = 0;
            for (int i = 0; i < 5000 && !id; ++i) {
                service.drainUploads();
                id = service.queryMesh(cooked.c_str());
                if (!id) std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            MeshHandle h; h.id = id;
            float r = -1, m = -1;
            CHECK(id && params(meshes, materials, h, r, m) && near(r, kR) && near(m, kM),
                  "AssetService's async load keeps them (%.3f, %.3f)", r, m);
        }
        reg.close();
        { std::error_code ec; fs::remove_all(root, ec); }
    }

    jobs::shutdown();
    shutdownTestDevice();

    if (g_failures) { std::printf("async_loader_test: %d FAILURE(S)\n", g_failures); return 1; }
    std::printf("async_loader_test: ALL PASS\n");
    return 0;
}
