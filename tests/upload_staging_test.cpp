// upload_staging_test — the engine's background loads stage nothing a create
// does not take (WO-099 slice 12). A blob staged on the worker and never
// drained (the service dropped with loads ready, a load failing late) is
// stranded for the life of the process: the seam has no free (render/gpu.h).
// The runtime keeps CPU bytes and stages them, without a copy, just before
// the create (gpu::adopt). Counted through a device wrapping bgfx's (Noop).
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <thread>

#include "gpu_test_device.h"

#include <assetlib/texture_asset.h>

#include "assets/cookers/mesh/mesh_cooker.h"
#include "render/asset_registry.h"
#include "render/gpu_backend.h"
#include "render/material_registry.h"
#include "render/texture_registry.h"
#include "runtime/services/asset_service.h"

namespace fs = std::filesystem;
static int g_bad = 0;
#define CHECK(c, ...) do { const bool ok_ = (c); std::printf(ok_ ? "  ok    " : "  FAIL  "); \
                           std::printf(__VA_ARGS__); std::printf("\n"); if (!ok_) ++g_bad; } while (0)

namespace {
std::atomic<int> g_staged{0}, g_copied{0}, g_taken{0}, g_released{0};
struct Release { gpu::ReleaseFn fn; void* user; };
gpu::Backend counted() {
    gpu::Backend b = gpu::bgfxBackend();
    b.copy = [](const void* d, uint32_t n) { ++g_staged; ++g_copied; return gpu::bgfxBackend().copy(d, n); };
    b.alloc = [](uint32_t n) { ++g_staged; ++g_copied; return gpu::bgfxBackend().alloc(n); };
    b.adopt = [](void* d, uint32_t n, gpu::ReleaseFn fn, void* user) {
        ++g_staged;
        return gpu::bgfxBackend().adopt(d, n, [](void* data, void* r) {
            ++g_released;
            const Release rel = *static_cast<Release*>(r);
            delete static_cast<Release*>(r);
            if (rel.fn) rel.fn(data, rel.user);
        }, new Release{fn, user});
    };
    b.createVertexBuffer = [](gpu::Blob* d, gpu::VertexFlags f) { ++g_taken; return gpu::bgfxBackend().createVertexBuffer(d, f); };
    b.createIndexBuffer = [](gpu::Blob* d, gpu::IndexFormat f) { ++g_taken; return gpu::bgfxBackend().createIndexBuffer(d, f); };
    b.createTexture2D = [](uint16_t w, uint16_t h, uint16_t m, uint32_t f, gpu::ColourSpace cs, gpu::Blob* d) {
        ++g_taken;
        return gpu::bgfxBackend().createTexture2D(w, h, m, f, cs, d);
    };
    return b;
}
void settle(AssetService& svc) {
    const auto t0 = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - t0 < std::chrono::seconds(10)) {
        while (svc.drainUploads()) {}
        if (svc.pendingCount() == 0) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}
}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("upload_staging_test\n");
    if (!initTestDevice()) return 1;
    TestDeviceScope device;
    static const gpu::Backend kCounted = counted();
    gpu::install(&kCounted);

    const fs::path root = fs::temp_directory_path() / "engine_upload_staging_test";
    const fs::path cache = root / ".cache";
    fs::remove_all(root);
    fs::create_directories(cache);
    {
        const fs::path obj = root / "tri.obj";
        { std::ofstream f(obj); f << "v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n"; }
        MeshCooker cooker;
        assetlib::CookContext ctx;
        ctx.sourcePath = obj;
        ctx.outputPath = cache / "tri.cooked";
        if (!cooker.cook(ctx).success) { std::printf("FAIL cook\n"); return 1; }
        assetlib::TextureAsset t;
        t.header.width = t.header.height = 4;
        t.header.format = assetlib::kTexRGBA8;
        t.header.mipCount = 1;
        t.pixels.assign(4 * 4 * 4, 0x80);
        if (!assetlib::saveTexture(t, cache / "grey.ctex")) { std::printf("FAIL texture\n"); return 1; }
    }

    std::printf("1. drained: each staged payload taken by a create, none copied\n");
    {
        AssetRegistry meshes;
        TextureRegistry textures;
        MaterialRegistry materials;
        AssetService svc({meshes, textures, materials});
        svc.setProjectRoot(root);
        svc.loadMeshAsync("tri.cooked");
        svc.loadTextureAsync("grey.ctex");
        settle(svc);
        CHECK(svc.queryMesh("tri.cooked") != 0 && svc.queryTexture("grey.ctex") != 0, "both loaded");
        CHECK(g_staged == 3 && g_taken == 3, "three payloads staged (%d), three taken (%d)", g_staged.load(), g_taken.load());
        CHECK(g_copied == 0, "none by a copy (%d): the parsed bytes themselves", g_copied.load());
        bgfx::frame();
        bgfx::frame();
        CHECK(g_released == g_staged, "and each released once the device is done (%d)", g_released.load());
    }

    std::printf("2. not drained: nothing staged the service drops\n");
    g_staged = g_copied = g_taken = 0;
    {
        AssetRegistry meshes;
        TextureRegistry textures;
        MaterialRegistry materials;
        AssetService svc({meshes, textures, materials});
        svc.setProjectRoot(root);
        svc.loadMeshAsync("tri.cooked");
        svc.loadTextureAsync("grey.ctex");
        std::this_thread::sleep_for(std::chrono::milliseconds(500));   // the worker has them ready
    }
    CHECK(g_staged == g_taken, "staged %d, taken %d: none stranded", g_staged.load(), g_taken.load());

    gpu::install(&gpu::bgfxBackend());
    fs::remove_all(root);
    std::printf(g_bad ? "FAILED\n" : "passed\n");
    return g_bad ? 1 : 0;
}
