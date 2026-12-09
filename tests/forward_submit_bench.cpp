// ── forward_submit_bench — 20 000 unbatched draws on wgpu and librhi ─────────
//
// render_submit_bench's method on the wgpu renderer (WO-146) or the librhi one
// (WO-090), `--renderer wgpu|librhi`: `draws` items on a grid
// in front of the camera, each its OWN mesh (so no two can share a draw),
// cycling through `materials` materials; each line the median of 31 frames
// after 5 warm-up frames. Timed on the CPU: recording (extract, cull, sort,
// pack: renderToBackbuffer) and submitting (encode, submit: frame()); and the
// GPU time from timestamp queries where the adapter has them. bgfx's pipeline
// stops at ForwardPipeline::kMaxDrawsPerFrame (4 096) because each draw's
// uniforms fill Metal's 8 MB scratch; wgpu's per-draw data is a storage buffer
// and librhi's a buffer read by the draw ID (G4), so every draw is drawn.
//
// Also a check (ctest runs `forward_submit_bench --renderer <r> --check`):
// 20 000 unbatched items are 20 000 draws, none dropped, with no GPU error.
// Numbers belong to an optimised build (Release; build-inst is the profiling
// tree).
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <vector>

#include <flecs.h>

#include "animation/skeleton_registry.h"
#include "components/mesh_renderer.h"
#include "core/jobs/jobs.h"
#include "core/transform.h"
#include "render/asset_registry.h"
#include "render/gpu.h"
#include "render/material_registry.h"
#include "render/mesh.h"
#include "render/texture_registry.h"
#include "render/vertex.h"
#include "render/view_math.h"
#if FORWARD_BENCH_WGPU
#include "render/wgpu/wgpu_forward.h"
#include "render/wgpu/wgpu_renderer.h"
#endif
#if FORWARD_BENCH_LIBRHI
#include "render/librhi/librhi_forward.h"
#include "render/librhi/librhi_renderer.h"
#endif

namespace {

constexpr int kSkip = 77;

double median(std::vector<double> v) {
    std::sort(v.begin(), v.end());
    return v.empty() ? -1.0 : v[v.size() / 2];
}

struct Line { double recordMs, submitMs, gpuMs; uint32_t drawCalls; };

template <class R>
Line measure(R& r, flecs::world& world, AssetRegistry& assets, MaterialRegistry& materials,
             uint32_t draws, uint32_t materialCount) {
    std::vector<MaterialHandle> mats;
    const float white[4] = {1, 1, 1, 1};
    for (uint32_t i = 0; i < materialCount; ++i) mats.push_back(materials.addMaterial(Material::standard(white, 0.7f, 0.0f)));
    // Its own mesh each: one triangle, its own buffers (a Mesh owns them).
    const Vertex tri[3] = {{{-0.4f, -0.4f, 0}, {0, 0, 1}}, {{0.4f, -0.4f, 0}, {0, 0, 1}}, {{0, 0.4f, 0}, {0, 0, 1}}};
    const uint16_t idx[3] = {0, 1, 2};
    std::vector<flecs::entity> items;
    std::vector<MeshHandle> meshes;
    items.reserve(draws);
    meshes.reserve(draws);
    for (uint32_t i = 0; i < draws; ++i) {
        Mesh m(gpu::createVertexBuffer(gpu::copy(tri, sizeof tri), Vertex::kVertexFlags),
               gpu::createIndexBuffer(gpu::copy(idx, sizeof idx), gpu::IndexFormat::U16), 3);
        m.boundsMin = {-0.5f, -0.5f, -0.5f};
        m.boundsMax = {0.5f, 0.5f, 0.5f};
        const MeshHandle mh = assets.addMesh(std::move(m));
        meshes.push_back(mh);
        Transform t;
        // A grid 200 across, all in view: nothing culled.
        t.position = {float(i % 200) - 100.0f, float(i / 200) - 50.0f, 0.0f};
        items.push_back(world.entity().set<Transform>(t).set<MeshRenderer>({mh, mats[i % materialCount]}));
    }
    float view[16], proj[16];
    viewmath::lookAt(view, {0, 0, 75}, {0, 0, 0}, {0, 1, 0});
    viewmath::perspective(proj, 110.0f, 1.0f, 0.1f, 500.0f, r.homogeneousDepth());
    const float clear[4] = {0, 0, 0, 1};
    std::vector<double> rec, sub, gpu;
    for (int f = 0; f < 36; ++f) {
        const auto t0 = std::chrono::steady_clock::now();
        r.renderToBackbuffer(view, proj, clear, nullptr);
        const auto t1 = std::chrono::steady_clock::now();
        r.frame();
        const auto t2 = std::chrono::steady_clock::now();
        if (f >= 5) {
            rec.push_back(std::chrono::duration<double, std::milli>(t1 - t0).count());
            sub.push_back(std::chrono::duration<double, std::milli>(t2 - t1).count());
            if (r.gpuTimeMs() >= 0) gpu.push_back(r.gpuTimeMs());
        }
    }
    const Line line{median(rec), median(sub), median(gpu), r.forwardStats().drawCalls};
    std::printf("draws %6u  materials %5u  drawn %6u  record %8.3f ms  submit %8.3f ms  gpu %8.3f ms\n", draws,
                materialCount, line.drawCalls, line.recordMs, line.submitMs, line.gpuMs);
    // Freed, so each line starts from the same seam: the seam's handles are
    // 16-bit, and the lines together make more buffers than it holds.
    for (auto& e : items) e.destruct();
    for (MeshHandle h : meshes) assets.removeMesh(h);
    return line;
}

template <class R>
int run(const char* name, bool check) {
    flecs::world world;
    AssetRegistry assets;
    TextureRegistry textures;
    MaterialRegistry materials;
    SkeletonRegistry skeletons;
    R r;
    if (!r.init(nullptr, 256, 256, world, assets, textures, materials, skeletons)) {
        std::printf("  skip  no %s device here: %s\n", name, r.initError().c_str());
        return kSkip;
    }
    std::printf("forward_submit_bench: %s, %u job workers%s\n", name, jobs::workerCount(),
                check ? " (--check: 20 000 unbatched draws)" : "");
    int failures = 0;
    if (check) {
        const Line l = measure(r, world, assets, materials, 20000, 64);
        const bool ok = l.drawCalls == 20000;
        std::printf("  %s  20 000 unbatched items are 20 000 draws, none dropped (%u)\n", ok ? "ok  " : "FAIL",
                    l.drawCalls);
        failures += !ok;
    } else {
        for (uint32_t d : {256u, 1024u, 4000u, 20000u})
            for (uint32_t m : {1u, 64u, 1024u}) measure(r, world, assets, materials, d, m);
    }
    world.delete_with<Transform>();
    r.shutdown();
    const bool clean = r.gpuErrors() == 0;
    std::printf("  %s  %s reported no validation error, shutdown included\n", clean ? "ok  " : "FAIL", name);
    failures += !clean;
    return failures ? 1 : 0;
}

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    bool check = false;
    const char* renderer = "wgpu";
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--check") == 0) check = true;
        else if (std::strcmp(argv[i], "--renderer") == 0 && i + 1 < argc) renderer = argv[++i];
    }
    jobs::init();
    int result = -1;
#if FORWARD_BENCH_WGPU
    if (std::strcmp(renderer, "wgpu") == 0) result = run<WgpuRenderer>("wgpu", check);
#endif
#if FORWARD_BENCH_LIBRHI
    if (std::strcmp(renderer, "librhi") == 0) result = run<LibrhiRenderer>("librhi", check);
#endif
    jobs::shutdown();
    if (result < 0) {
        std::printf("forward_submit_bench: no renderer \"%s\" in this build (wgpu, librhi)\n", renderer);
        return 2;
    }
    return result;
}
