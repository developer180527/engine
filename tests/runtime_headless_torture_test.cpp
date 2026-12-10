// ── runtime_headless_torture_test — the runtime's own paths, abused ──────────
//
// 1. Staging (WO-099 slice 12, BUG-0295). AssetServices on a counting device
//    (bgfx Noop): random background and immediate loads of good and bad files,
//    drains of random length, unloads, and services dropped with loads still
//    on the worker or ready and undrained. After each: every payload staged was
//    taken by a create, none copied, and each released once the device was
//    done; with uploads off (slice 10), nothing staged at all. The registries
//    end empty once everything is unloaded.
// 2. PrevTransform (WO-155 stage 0, its change stream). A headless runtime,
//    Plays started and stopped in place and as snapshots; between steps random
//    writes (set, in place declared, made, deleted with subtrees, reparented,
//    cameras given and taken). After each step every entity with a Transform
//    and no Camera has a PrevTransform equal, bit for bit, to the Transform it
//    entered the step with; a camera has none, so one that stops being a
//    camera starts from its pose (BUG-0297: it kept the pose from before).
//
//   runtime_headless_torture_test quick           8 rounds, 4 Plays x 150 steps
//   runtime_headless_torture_test <rounds> <plays> <steps>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "gpu_test_device.h"
#include <assetlib/mesh_asset.h>
#include <assetlib/texture_asset.h>
#include "components/camera.h"
#include "components/change_stream.h"
#include "components/prev_transform.h"
#include "render/asset_registry.h"
#include "render/gpu_backend.h"
#include "render/material_registry.h"
#include "render/primitive_library.h"
#include "render/texture_registry.h"
#include "render/vertex.h"
#include "runtime/platform/headless_platform.h"
#include "runtime/runtime.h"
#include "runtime/services/asset_service.h"

namespace fs = std::filesystem;

namespace {

int g_failures = 0;
void fail(const std::string& what) {
    if (g_failures < 30) std::printf("  FAIL  %s\n", what.c_str());
    ++g_failures;
}

// ── 1. staging ──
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

void writeTexture(const fs::path& p, uint32_t size) {
    assetlib::TextureAsset t;
    t.header.width = t.header.height = size;
    t.header.format = assetlib::kTexRGBA8;
    t.header.mipCount = 1;
    t.pixels.assign(size * size * 4, 0x80);
    assetlib::saveTexture(t, p);
}
void writeCube(const fs::path& p, const char* tex, float half) {
    assetlib::MeshAsset m;
    std::vector<Vertex> v;
    std::vector<uint32_t> idx;
    PrimitiveLibrary::cubeGeometry(v, idx);
    m.header.vertexFlags = Vertex::kVertexFlags;
    m.header.vertexStride = sizeof(Vertex);
    m.header.vertexCount = uint32_t(v.size());
    m.header.indexCount = uint32_t(idx.size());
    m.header.submeshCount = 1;
    m.header.materialCount = 1;
    for (int i = 0; i < 3; ++i) { m.header.boundsMin[i] = -half; m.header.boundsMax[i] = half; }
    m.vertexData.assign(reinterpret_cast<const uint8_t*>(v.data()), reinterpret_cast<const uint8_t*>(v.data() + v.size()));
    m.indexData.assign(reinterpret_cast<const uint8_t*>(idx.data()),
                       reinterpret_cast<const uint8_t*>(idx.data() + idx.size()));
    assetlib::MeshSubmesh sub;
    sub.indexCount = m.header.indexCount;
    m.submeshes.push_back(sub);
    assetlib::CookedMaterial cm;
    if (tex) {
        cm.flags = assetlib::kMatFlag_HasBaseColor;
        std::snprintf(cm.baseColorPath, sizeof cm.baseColorPath, "%s", tex);
    }
    m.materials.push_back(cm);
    assetlib::saveMesh(m, p);
}

void staging(int rounds, uint32_t seed) {
    std::printf("1. staging: %d rounds\n", rounds);
    const fs::path root = fs::temp_directory_path() / "runtime_headless_torture";
    const fs::path cache = root / ".cache";
    fs::remove_all(root);
    fs::create_directories(cache);
    std::vector<std::string> meshes, textures, bad;
    for (int i = 0; i < 4; ++i) {
        writeTexture(cache / ("t" + std::to_string(i) + ".ctex"), 4u << i);
        textures.push_back("t" + std::to_string(i) + ".ctex");
    }
    for (int i = 0; i < 6; ++i) {   // some share a texture, some name a missing one, some none
        const char* tex = i % 3 == 0 ? "t0.ctex" : i % 3 == 1 ? "nope.ctex" : nullptr;
        writeCube(cache / ("m" + std::to_string(i) + ".cmesh"), tex, 0.5f + float(i));
        meshes.push_back("m" + std::to_string(i) + ".cmesh");
    }
    { std::ofstream(cache / "junk.cmesh") << "not a mesh at all"; }
    { std::ofstream(cache / "junk.ctex") << "nor a texture"; }
    bad = {"junk.cmesh", "junk.ctex", "missing.cmesh", "missing.ctex"};

    static const gpu::Backend kCounted = counted();
    std::mt19937 rng(seed);
    auto rnd = [&](uint32_t n) { return n ? uint32_t(rng() % n) : 0u; };
    int dropped = 0, offRounds = 0, g_copiesTotal = 0, g_adoptedTotal = 0;
    for (int round = 0; round < rounds && g_failures < 30; ++round) {
        gpu::install(&kCounted);
        g_staged = g_copied = g_taken = g_released = 0;
        const bool uploadsOff = rnd(4) == 0;
        offRounds += uploadsOff;
        bool drop = false;
        {
            AssetRegistry reg;
            TextureRegistry texReg;
            MaterialRegistry mats;
            AssetService svc({reg, texReg, mats});
            svc.setProjectRoot(root);
            svc.setUploads(!uploadsOff);
            std::map<uint32_t, int> syncHeld;
            std::vector<uint32_t> asyncHeld, asyncTex;
            for (int op = 0; op < 120; ++op) {
                switch (rnd(8)) {
                case 0: svc.loadMeshAsync(meshes[3 + rnd(3)].c_str()); break;
                case 1: svc.loadTextureAsync(textures[rnd(4)].c_str()); break;
                case 2: { const std::string& b = bad[rnd(4)];
                          if (b.find(".cmesh") != std::string::npos) svc.loadMeshAsync(b.c_str()); else svc.loadTextureAsync(b.c_str());
                          break; }
                case 3: for (uint32_t i = rnd(6); i > 0 && svc.drainUploads(); --i) {} break;
                case 4: { const MeshHandle h = svc.loadMesh((cache / meshes[rnd(3)]).string().c_str());
                          if (h.valid()) ++syncHeld[h.id]; break; }
                case 5: if (!syncHeld.empty()) {
                            auto it = syncHeld.begin();
                            std::advance(it, rnd(uint32_t(syncHeld.size())));
                            if (!svc.unloadMesh(MeshHandle{it->first})) fail("an immediate mesh would not unload");
                            if (--it->second == 0) syncHeld.erase(it);
                        }
                        break;
                case 6: {   // take what is loaded in the background, and sometimes let it go
                    const std::string& m = meshes[3 + rnd(3)];
                    if (const uint32_t h = svc.queryMesh(m.c_str()); h && rnd(2) == 0 && svc.unloadMesh(MeshHandle{h}))
                        (void)0;
                    break;
                }
                default: std::this_thread::sleep_for(std::chrono::microseconds(rnd(400))); break;
                }
            }
            drop = rnd(3) == 0;   // dropped with loads in flight, ready or not
            if (drop) {
                ++dropped;
                if (rnd(2)) std::this_thread::sleep_for(std::chrono::milliseconds(rnd(30)));
            } else {
                const auto t0 = std::chrono::steady_clock::now();
                while (std::chrono::steady_clock::now() - t0 < std::chrono::seconds(10)) {
                    while (svc.drainUploads()) {}
                    if (svc.pendingCount() == 0) break;
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                for (auto& [h, n] : syncHeld) for (int i = 0; i < n; ++i) svc.unloadMesh(MeshHandle{h});
                for (size_t i = 3; i < meshes.size(); ++i)
                    if (const std::string& m = meshes[i]; true)
                    if (const uint32_t h = svc.queryMesh(m.c_str())) svc.unloadMesh(MeshHandle{h});
                for (const std::string& t : textures)
                    if (const uint32_t h = svc.queryTexture(t.c_str())) svc.unloadTexture(TextureHandle{h});
                if (reg.meshCount() != 0)
                    fail("round " + std::to_string(round) + ": " + std::to_string(reg.meshCount()) + " meshes left after every unload");
            }
        }
        for (int i = 0; i < 3; ++i) bgfx::frame();
        char b[200];
        std::snprintf(b, sizeof b, "round %d (%s%s): staged %d, taken %d, copied %d, released %d", round,
                      uploadsOff ? "uploads off" : "uploads on", drop ? ", dropped" : "", g_staged.load(), g_taken.load(),
                      g_copied.load(), g_released.load());
        // Background loads adopt their bytes (released once the device is
        // done); immediate ones copy a vector the create takes at once.
        if (g_staged != g_taken || g_released != g_staged - g_copied || (uploadsOff && g_staged != 0)) fail(b);
        g_copiesTotal += g_copied;
        g_adoptedTotal += g_staged - g_copied;
    }
    gpu::install(&gpu::bgfxBackend());
    std::error_code ec;
    fs::remove_all(root, ec);
    std::printf("  %d rounds, %d dropped in flight, %d with uploads off; %d payloads adopted, %d copied (immediate loads)\n",
                rounds, dropped, offRounds, g_adoptedTotal, g_copiesTotal);
}

// ── 2. PrevTransform ──
Transform at(float x, float y, float z) {
    Transform t;
    t.position = {x, y, z};
    return t;
}

void history(int plays, int steps, uint32_t seed) {
    std::printf("2. PrevTransform: %d Plays x %d steps\n", plays, steps);
    EngineConfig cfg;
    cfg.openAssetDatabase = false;
    EngineRuntime engine;
    if (!engine.init(cfg, std::make_unique<HeadlessPlatform>())) { fail("init"); return; }
    std::mt19937 rng(seed);
    auto rnd = [&](uint32_t n) { return n ? uint32_t(rng() % n) : 0u; };
    auto rf = [&](float a, float b) { return a + (b - a) * float(rng() % 10000) / 10000.0f; };
    uint64_t checked = 0;
    for (int play = 0; play < plays && g_failures < 30; ++play) {
        const bool snapshot = play % 2 == 1;
        engine.startSimulation(snapshot ? EngineRuntime::SimMode::Snapshot : EngineRuntime::SimMode::InPlace);
        flecs::world& w = engine.simWorld();
        std::vector<flecs::entity> es;
        std::map<flecs::entity_t, const char*> lastWrite;
        for (int i = 0; i < 200; ++i) es.push_back(w.entity().set<Transform>(at(rf(-9, 9), 0, 0)));
        for (int s = 0; s < steps && g_failures < 30; ++s) {
            for (int k = int(rnd(40)); k > 0; --k) {
                flecs::entity e = es[rnd(uint32_t(es.size()))];
                if (!e.is_alive()) { e = w.entity().set<Transform>(at(0, 0, 0)); es.push_back(e); continue; }
                switch (rnd(10)) {
                case 0: case 1: e.set<Transform>(at(rf(-9, 9), rf(-9, 9), rf(-9, 9))); break;
                case 2: case 3: {
                    if (!e.has<Transform>()) break;
                    Transform& t = e.get_mut<Transform>();
                    t.position.y += 1.0f;
                    t.rotation = bx::fromEuler({rf(0, 3), 0, 0});
                    changes::markChanged<Transform>(e);
                    break;
                }
                case 4: es.push_back(w.entity().set<Transform>(at(rf(-9, 9), 1, 1))); break;
                case 5: e.destruct(); break;
                case 6: { flecs::entity p = es[rnd(uint32_t(es.size()))];
                          bool cycle = false;
                          for (flecs::entity x = p; x; x = x.parent()) cycle |= x == e;
                          if (p.is_alive() && !cycle) e.child_of(p);
                          break; }
                case 7: if (e.has<Camera>()) { e.remove<Camera>(); lastWrite[e.id()] = "camera taken"; }
                        else if (rnd(4) == 0) { e.set<Camera>({}); lastWrite[e.id()] = "camera given"; }
                        break;
                case 8: e.remove<Transform>(); lastWrite[e.id()] = "Transform removed"; break;
                default: if (!e.has<Transform>()) { e.set<Transform>(at(2, 2, 2)); lastWrite[e.id()] = "Transform added"; } break;
                }
            }
            if (es.size() > 2000) es.erase(es.begin(), es.begin() + 500);
            // What each entity enters the step with.
            std::map<flecs::entity_t, Transform> entering;
            w.each([&](flecs::entity e, const Transform& t) { entering[e.id()] = t; });
            engine.tickSimulation(0.02f);
            for (auto& [id, t] : entering) {
                flecs::entity e = w.entity(id);
                if (!e.is_alive()) continue;
                const PrevTransform* p = e.try_get<PrevTransform>();
                ++checked;
                if (e.has<Camera>()) {   // keeps none: taken, a newcomer again from its pose (BUG-0297)
                    if (p) fail("a camera with a PrevTransform after a step");
                    continue;
                }
                if (!p) { fail("an entity with a Transform and no PrevTransform after a step"); continue; }
                if (std::memcmp(&p->position, &t.position, sizeof t.position) || std::memcmp(&p->rotation, &t.rotation, sizeof t.rotation) ||
                    std::memcmp(&p->scale, &t.scale, sizeof t.scale)) {
                    char b[200];
                    std::snprintf(b, sizeof b, "[last structural: %s] Play %d (%s) step %d: PrevTransform (%.3f %.3f %.3f) is not what it entered with (%.3f %.3f %.3f)",
                                  lastWrite.count(id) ? lastWrite[id] : "none", play, snapshot ? "snapshot" : "in place", s, p->position.x, p->position.y, p->position.z,
                                  t.position.x, t.position.y, t.position.z);
                    fail(b);
                }
            }
        }
        engine.stopSimulation();
    }
    engine.shutdown();
    std::printf("  %llu entity-steps checked\n", (unsigned long long)checked);
}

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const bool quick = argc > 1 && std::strcmp(argv[1], "quick") == 0;
    const int rounds = quick ? 8 : argc > 1 ? std::atoi(argv[1]) : 120;
    const int plays = quick ? 4 : argc > 2 ? std::atoi(argv[2]) : 20;
    const int steps = quick ? 150 : argc > 3 ? std::atoi(argv[3]) : 600;
    std::printf("runtime_headless_torture_test\n");
    if (!initTestDevice()) return 1;
    {
        TestDeviceScope device;
        staging(rounds, 0xBEEF);
    }
    history(plays, steps, 0xF00D);
    if (g_failures) {
        std::printf("runtime_headless_torture_test: %d FAILURE(S)\n", g_failures);
        return 1;
    }
    std::printf("runtime_headless_torture_test: all passed\n");
    return 0;
}
