// ── render_list_torture_test — the retained render list, frame after frame ────
// (WO-155 stage 0.) Random frames over a world of a few thousand entities: each
// frame some random writes, then one extractor with the kept list and one that
// extracts from the queries every frame (the oracle) build the same views, from
// a near and a far camera (LOD is per view), item for item and bit for bit.
//
// Writes, every one declared as the engine's writers declare them: moves by
// set and in place (one, many, past the parallel threshold), parents moved,
// meshes and material overrides swapped, a mesh that does not resolve, LOD
// chains given, changed and taken, PrevTransform given and caught up with
// interpolation alphas below 1, entities made and deleted (subtrees with
// them), reparented, unparented, disabled, enabled, made prefabs, Transform
// or MeshRenderer taken away, meshes registered and removed (the registry's
// revision). A second world (a Play's) is built in the same frames, and now
// and then ended and made again, its caches reset as the runtime resets them.
//
//   render_list_torture_test quick            6 seeds x 300 frames
//   render_list_torture_test <seeds> <frames>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include <flecs.h>

#include "components/change_stream.h"
#include "components/lod_mesh.h"
#include "components/mesh_renderer.h"
#include "components/prev_transform.h"
#include "core/jobs/jobs.h"
#include "core/transform.h"
#include "render/asset_registry.h"
#include "render/mesh.h"
#include "render/scene_extractor.h"

namespace {

int g_failures = 0;
uint64_t g_frames = 0, g_kept = 0, g_computed = 0, g_items = 0;

std::string differ(const RenderView& a, const RenderView& b) {
    char buf[160];
    if (a.items.size() != b.items.size()) {
        std::snprintf(buf, sizeof buf, "%zu items against %zu", a.items.size(), b.items.size());
        return buf;
    }
    for (std::size_t i = 0; i < a.items.size(); ++i) {
        const RenderItem& x = a.items[i];
        const RenderItem& y = b.items[i];
        const char* what = std::memcmp(&x.model, &y.model, sizeof x.model) ? "model"
                         : x.mesh != y.mesh ? "mesh"
                         : x.meshKey != y.meshKey || x.matKey != y.matKey ? "keys"
                         : std::memcmp(&a.cull.sphere[i], &b.cull.sphere[i], sizeof(CullSphere)) ? "sphere"
                         : a.cull.keyBase[i] != b.cull.keyBase[i] ? "keyBase" : nullptr;
        if (what) {
            std::snprintf(buf, sizeof buf, "item %zu of %zu: %s", i, a.items.size(), what);
            return buf;
        }
    }
    return "";
}

Transform at(float x, float y, float z) {
    Transform t;
    t.position = {x, y, z};
    return t;
}

struct Scene {
    std::unique_ptr<flecs::world> w;
    std::vector<flecs::entity> es;   // may hold dead ones: checked before use
};

struct Torture {
    uint32_t seed;
    std::mt19937 rng;
    AssetRegistry assets;
    std::vector<MeshHandle> meshes;   // live registry entries
    // The worlds first: members go in reverse, and an extractor's cached
    // queries must not outlive the world they were made on.
    Scene main, play;
    SceneExtractor kept, fresh;
    float nearV[16], nearP[16], farV[16], farP[16];
    int frame = 0;

    uint32_t rnd(uint32_t n) { return n ? std::uniform_int_distribution<uint32_t>(0, n - 1)(rng) : 0; }
    bool chance(uint32_t pct) { return rnd(100) < pct; }
    float rf(float a, float b) { return std::uniform_real_distribution<float>(a, b)(rng); }

    MeshHandle addMesh(float half) {
        static uint16_t n = 1;
        Mesh m(gpu::VertexBufferHandle{uint16_t(1 + (n++ % 4000))}, gpu::IndexBufferHandle{uint16_t(1 + (n % 4000))}, 36);
        m.boundsMin = {-half, -half, -half};
        m.boundsMax = {half, half, half};
        const MeshHandle h = assets.addMesh(std::move(m));
        meshes.push_back(h);
        return h;
    }
    MeshHandle someMesh() { return meshes[rnd(uint32_t(meshes.size()))]; }
    static constexpr MeshHandle kMissing{9999};   // does not resolve: a gap, built each frame

    explicit Torture(uint32_t s) : seed(s), rng(s) {
        for (int i = 0; i < 6; ++i) addMesh(0.25f + 0.5f * float(i));
        bx::mtxLookAt(nearV, {0.0f, 0.0f, -30.0f}, {0.0f, 0.0f, 0.0f});
        bx::mtxProj(nearP, 60.0f, 1.0f, 0.1f, 1000.0f, false);
        bx::mtxLookAt(farV, {0.0f, 0.0f, -600.0f}, {0.0f, 0.0f, 0.0f});
        bx::mtxProj(farP, 60.0f, 1.0f, 0.1f, 2000.0f, false);
        main.w = std::make_unique<flecs::world>();
        kept.attach(*main.w, assets, nullptr);
        fresh.attach(*main.w, assets, nullptr);
        kept.setRetainedTable(false);
        fresh.setRetainedTable(false);
        kept.setRetainedList(true);
        fresh.setRetainedList(false);
        populate(main, 2600 + rnd(800));
        newPlay();
    }

    void newPlay() {
        play.w = std::make_unique<flecs::world>();
        play.es.clear();
        populate(play, 200 + rnd(600));
    }

    flecs::entity make(Scene& s) {
        flecs::world& w = *s.w;
        flecs::entity e = w.entity().set<Transform>(at(rf(-40, 40), rf(-30, 30), rf(0, 40)));
        if (chance(85)) e.set<MeshRenderer>({someMesh(), {}});
        if (chance(10) && !s.es.empty()) {
            flecs::entity p = s.es[rnd(uint32_t(s.es.size()))];
            if (p.is_alive()) e.child_of(p);
        }
        if (chance(8)) lod(e);
        s.es.push_back(e);
        return e;
    }
    void populate(Scene& s, uint32_t n) { for (uint32_t i = 0; i < n; ++i) make(s); }
    void lod(flecs::entity e) {
        LodMesh l;
        l.count = uint8_t(1 + rnd(3));
        for (int i = 0; i < l.count; ++i) l.mesh[i] = someMesh();
        e.set<LodMesh>(l);
    }

    flecs::entity pick(Scene& s) {
        for (int tries = 0; tries < 6 && !s.es.empty(); ++tries) {
            const uint32_t i = rnd(uint32_t(s.es.size()));
            if (s.es[i].is_alive()) return s.es[i];
            s.es[i] = s.es.back();   // drop the dead
            s.es.pop_back();
        }
        return flecs::entity{};
    }
    bool under(flecs::entity e, flecs::entity of) {
        for (flecs::entity x = e; x; x = x.parent()) if (x == of) return true;
        return false;
    }

    void move(flecs::entity e) {
        if (!e.has<Transform>()) return;
        if (chance(50)) {
            e.set<Transform>(at(rf(-40, 40), rf(-30, 30), rf(0, 40)));
        } else {
            Transform& t = e.get_mut<Transform>();
            t.position.x += rf(-1, 1);
            t.rotation = bx::fromEuler({rf(0, 3), rf(0, 3), 0});
            t.scale = {rf(0.5f, 2), rf(0.5f, 2), rf(0.5f, 2)};
            changes::markChanged<Transform>(e);
        }
    }

    void write(Scene& s) {
        flecs::world& w = *s.w;
        const uint32_t r = rnd(100);
        flecs::entity e = pick(s);
        if (!e) { make(s); return; }
        if (r < 30) move(e);
        else if (r < 33) {   // many, past the parallel threshold sometimes
            const uint32_t n = chance(30) ? 2100 + rnd(600) : 1 + rnd(300);
            for (uint32_t i = 0; i < n; ++i) if (flecs::entity x = pick(s)) move(x);
        } else if (r < 38) { if (e.has<MeshRenderer>()) e.set<MeshRenderer>({someMesh(), {}}); }
        else if (r < 41) {
            if (e.has<MeshRenderer>()) {
                MeshRenderer m = e.get<MeshRenderer>();
                m.materialOverride = chance(50) ? MaterialHandle{1 + rnd(20)} : MaterialHandle{};
                e.set<MeshRenderer>(m);
            }
        } else if (r < 44) { if (chance(60)) lod(e); else e.remove<LodMesh>(); }
        else if (r < 50) {   // history: given, caught up, or set elsewhere
            if (!e.has<Transform>()) return;
            const Transform& t = e.get<Transform>();
            if (chance(50)) e.set<PrevTransform>({t.position, t.rotation, t.scale});
            else e.set<PrevTransform>({{t.position.x - 1, t.position.y, t.position.z}, t.rotation, t.scale});
        } else if (r < 52) e.remove<PrevTransform>();
        else if (r < 58) make(s);
        else if (r < 63) e.destruct();   // its subtree with it
        else if (r < 68) {
            flecs::entity p = pick(s);
            if (p && !under(p, e)) e.child_of(p);
        } else if (r < 71) e.remove(flecs::ChildOf, flecs::Wildcard);
        else if (r < 75) { if (e.has(flecs::Disabled)) e.remove(flecs::Disabled); else e.add(flecs::Disabled); }
        else if (r < 77) { if (e.has(flecs::Prefab)) e.remove(flecs::Prefab); else e.add(flecs::Prefab); }
        else if (r < 79) e.remove<MeshRenderer>();
        else if (r < 80) e.remove<Transform>();
        else if (r < 82) { if (!e.has<Transform>()) e.set<Transform>(at(0, 0, 10)); }
        else if (r < 83) {   // a mesh registered, or one no entity names removed
            if (chance(50) || meshes.size() < 4) addMesh(rf(0.2f, 3.0f));
            else {
                const uint32_t i = rnd(uint32_t(meshes.size()));
                const MeshHandle h = meshes[i];
                bool named = false;
                for (Scene* sc : {&main, &play}) {
                    sc->w->each([&](const MeshRenderer& m) { named |= m.mesh == h; });
                    sc->w->each([&](const LodMesh& l) { for (int k = 0; k < l.count; ++k) named |= l.mesh[k] == h; });
                }
                if (!named) { assets.removeMesh(h); meshes.erase(meshes.begin() + i); }
            }
        } else if (r < 84 && chance(15)) {   // a gap: a mesh that does not resolve, repaired below
            if (e.has<MeshRenderer>()) e.set<MeshRenderer>({kMissing, {}});
        } else if (r < 84) {   // a deferred block
            w.defer_begin();
            for (int i = 0; i < 1 + int(rnd(20)); ++i)
                if (flecs::entity x = pick(s)) {
                    if (chance(50)) x.set<Transform>(at(rf(-40, 40), 0, rf(0, 40)));
                    else if (chance(50)) x.set<MeshRenderer>({someMesh(), {}});
                    else x.add(flecs::Disabled);
                }
            w.defer_end();
        }
    }

    void repairGaps(Scene& s) {
        std::vector<flecs::entity> gaps;
        s.w->each([&](flecs::entity e, const MeshRenderer& m) { if (m.mesh == kMissing) gaps.push_back(e); });
        for (flecs::entity e : gaps) e.set<MeshRenderer>({someMesh(), {}});
    }

    void build(Scene& s, const char* name, float alpha) {
        kept.setSimAlpha(alpha);
        fresh.setSimAlpha(alpha);
        const std::string n = differ(kept.build(*s.w, nearV, nearP), fresh.build(*s.w, nearV, nearP));
        const std::string f = differ(kept.build(*s.w, farV, farP), fresh.build(*s.w, farV, farP));
        if (!n.empty() || !f.empty()) {
            if (g_failures < 20)
                std::printf("  FAIL  seed %u frame %d, %s world: near: %s / far: %s\n", seed, frame, name,
                            n.empty() ? "same" : n.c_str(), f.empty() ? "same" : f.c_str());
            ++g_failures;
        }
        const SceneExtractor::ListStats st = kept.listStats(*s.w);
        g_kept += st.kept;
        g_computed += st.computed;
        g_items += st.items;
    }

    void run(int frames) {
        for (frame = 0; frame < frames && g_failures < 20; ++frame) {
            const int writes = chance(20) ? 0 : int(rnd(chance(10) ? 200 : 12));   // still frames too
            for (int i = 0; i < writes; ++i) write(main);
            for (int i = 0; i < writes / 3; ++i) write(play);
            if (chance(30)) { repairGaps(main); repairGaps(play); }
            const float alpha = chance(50) ? 1.0f : rf(0.0f, 1.0f);
            build(main, "main", alpha);
            build(play, "play", alpha);
            kept.endFrame();
            fresh.endFrame();
            ++g_frames;
            if (chance(2)) {   // the Play ends; a new one, its caches reset as the runtime does
                kept.resetWorldCaches();
                fresh.resetWorldCaches();
                newPlay();
            }
        }
        kept.resetWorldCaches();
        fresh.resetWorldCaches();
    }
};

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const bool quick = argc > 1 && std::strcmp(argv[1], "quick") == 0;
    const int seeds = quick ? 6 : argc > 1 ? std::atoi(argv[1]) : 40;
    const int frames = quick ? 300 : argc > 2 ? std::atoi(argv[2]) : 2000;
    std::printf("render_list_torture_test: %d seeds x %d frames\n", seeds, frames);
    jobs::init();
    for (int i = 0; i < seeds && g_failures < 20; ++i) {
        Torture t(0x5EEDu + uint32_t(i) * 104729u);
        t.run(frames);
    }
    jobs::shutdown();
    std::printf("  %llu frames, %llu builds kept, %.1f items computed per build of %.1f\n",
                (unsigned long long)g_frames, (unsigned long long)g_kept,
                g_frames ? double(g_computed) / double(g_frames * 2) : 0.0,
                g_frames ? double(g_items) / double(g_frames * 2) : 0.0);
    if (g_failures) {
        std::printf("render_list_torture_test: %d FAILURE(S)\n", g_failures);
        return 1;
    }
    std::printf("render_list_torture_test: all passed\n");
    return 0;
}
