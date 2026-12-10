// ── render_list_test — the extractor's retained render list (WO-155 stage 0) ──
//
// SceneExtractor keeps each world's items between frames and computes again
// only what changed (docs/architecture/frame-graph.md). The oracle is a second
// extractor with the list off, which extracts every view from the queries as
// every frame did before: after each change, both must produce the same view,
// item for item and bit for bit, from two cameras (LOD is per view). And the
// kept one must have done less: a still frame computes nothing.
//
// Headless, no GPU: meshes carry made-up buffer handles, which gpu::destroy
// ignores with no backend installed.
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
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

namespace { int g_failures = 0; }
#define CHECK(cond, ...) do {                                       \
    if (!(cond)) { std::printf("  FAIL  " __VA_ARGS__);            \
                   std::printf("  (%s:%d)\n", __FILE__, __LINE__); \
                   ++g_failures; }                                  \
    else { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); } \
} while (0)

static MeshHandle addCube(AssetRegistry& assets, uint16_t n, float half) {
    Mesh m(gpu::VertexBufferHandle{n}, gpu::IndexBufferHandle{n}, 36);
    m.boundsMin = {-half, -half, -half};
    m.boundsMax = { half,  half,  half};
    return assets.addMesh(std::move(m));
}

static Transform at(float x, float y, float z) {
    Transform t;
    t.position = {x, y, z};
    return t;
}

// The camera at (0, 0, -dist) looking down +Z.
static void camera(float dist, float view[16], float proj[16]) {
    bx::mtxLookAt(view, {0.0f, 0.0f, -dist}, {0.0f, 0.0f, 0.0f});
    bx::mtxProj(proj, 60.0f, 1.0f, 0.1f, 1000.0f, false);
}

// The first difference between two views, or "" when equal.
static std::string differ(const RenderView& a, const RenderView& b) {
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
            std::snprintf(buf, sizeof buf, "item %zu: %s", i, what);
            return buf;
        }
    }
    return "";
}

int main() {
    jobs::init();   // the parallel paths: past 2048 items
    flecs::world w;
    AssetRegistry assets;
    const MeshHandle cube = addCube(assets, 1, 0.5f);
    const MeshHandle big  = addCube(assets, 2, 2.0f);
    const MeshHandle lod1 = addCube(assets, 3, 0.5f);

    SceneExtractor kept, fresh;
    kept.attach(w, assets, nullptr);
    fresh.attach(w, assets, nullptr);
    kept.setRetainedTable(false);
    fresh.setRetainedTable(false);
    kept.setRetainedList(true);
    fresh.setRetainedList(false);

    float nearV[16], nearP[16], farV[16], farP[16];
    camera(20.0f, nearV, nearP);
    camera(400.0f, farV, farP);

    // A frame: both cameras, each compared with the oracle.
    auto frame = [&](const char* what, float alpha = 1.0f) {
        kept.setSimAlpha(alpha);
        fresh.setSimAlpha(alpha);
        const std::string n = differ(kept.build(w, nearV, nearP), fresh.build(w, nearV, nearP));
        const std::string f = differ(kept.build(w, farV, farP), fresh.build(w, farV, farP));
        CHECK(n.empty() && f.empty(), "%s: the kept list draws what a fresh extraction does%s%s%s%s", what,
              n.empty() ? "" : " (near: ", n.c_str(), f.empty() ? "" : ") (far: ", f.c_str());
        kept.endFrame();
        fresh.endFrame();
        return kept.listStats(w);
    };

    // 3 000 parentless cubes (parallel chunks), some with an LOD chain, and
    // 40 parents without a mesh, each with two cubes under it, one deeper.
    std::vector<flecs::entity> flat;
    for (int i = 0; i < 3000; ++i) {
        flecs::entity e = w.entity().set<Transform>(at(float(i % 60) - 30.0f, float(i / 60) - 25.0f, 10.0f))
                                    .set<MeshRenderer>({cube, {}});
        if (i % 7 == 0) {
            LodMesh l;
            l.mesh[0] = lod1;
            l.count = 1;
            e.set<LodMesh>(l);
        }
        flat.push_back(e);
    }
    std::vector<flecs::entity> parents, kids;
    for (int i = 0; i < 40; ++i) {
        flecs::entity p = w.entity().set<Transform>(at(float(i) - 20.0f, 30.0f, 10.0f));
        flecs::entity a = w.entity().child_of(p).set<Transform>(at(0.0f, 1.0f, 0.0f)).set<MeshRenderer>({cube, {}});
        flecs::entity b = w.entity().child_of(a).set<Transform>(at(0.0f, 1.0f, 0.0f)).set<MeshRenderer>({big, {}});
        parents.push_back(p);
        kids.push_back(a);
        kids.push_back(b);
    }

    SceneExtractor::ListStats s = frame("first frame");
    CHECK(!s.kept && s.items == 3080, "the first frame builds the list (%u items)", s.items);
    s = frame("still");
    CHECK(s.kept && s.computed == 0, "a still frame keeps it and computes nothing (%u)", s.computed);

    // In place, declared; and by set<>.
    flat[5].get_mut<Transform>().position.x += 1.0f;
    changes::markChanged<Transform>(flat[5]);
    flat[6].set<Transform>(at(1.0f, 2.0f, 3.0f));
    s = frame("two moved");
    CHECK(s.kept && s.computed == 2, "two moved: two computed (%u)", s.computed);

    // Many at once: past 2048, the refresh runs on the job pool.
    for (int i = 0; i < 2500; ++i) {
        flat[i].get_mut<Transform>().position.y += 0.5f;
        changes::markChanged<Transform>(flat[i]);
    }
    s = frame("2 500 moved");
    CHECK(s.kept && s.computed == 2500, "2 500 moved: 2 500 computed, in parallel (%u)", s.computed);

    // A parent with no mesh moves: the items under it, at every depth.
    parents[3].set<Transform>(at(100.0f, 0.0f, 10.0f));
    s = frame("a parent moved");
    CHECK(s.kept && s.computed == 2, "a parent moved: its two descendants computed (%u)", s.computed);

    // A mesh swapped, a material overridden.
    flat[10].set<MeshRenderer>({big, {}});
    MeshRenderer over{cube, {}};
    over.materialOverride = MaterialHandle{7};
    flat[11].set<MeshRenderer>(over);
    s = frame("a mesh and a material changed");
    CHECK(s.kept && s.computed == 2, "and only those computed (%u)", s.computed);

    // Interpolation: PrevTransform behind Transform, alpha below 1, over
    // frames with no change at all: those items follow alpha every frame.
    for (int i = 0; i < 50; ++i) w.entity(flat[100 + i]).set<PrevTransform>({});   // structural: a build
    frame("PrevTransform given");
    for (int k = 0; k < 3; ++k) frame("interpolating, frame start", 0.25f + 0.1f * float(k));
    s = frame("interpolating", 0.6f);
    CHECK(s.kept && s.computed == 50, "fifty interpolating: fifty computed each frame (%u)", s.computed);
    for (int i = 0; i < 50; ++i) {   // caught up: equal to Transform, reported
        const Transform& t = flat[100 + i].get<Transform>();
        flat[100 + i].set<PrevTransform>({t.position, t.rotation, t.scale});
    }
    frame("caught up", 0.6f);
    s = frame("caught up, still", 0.7f);
    CHECK(s.kept && s.computed == 0, "and none once caught up (%u)", s.computed);

    // A parent interpolating: its descendants follow alpha without being reported.
    parents[5].set<PrevTransform>({});
    frame("a parent's PrevTransform given", 0.5f);
    s = frame("a parent interpolating", 0.55f);
    CHECK(s.kept && s.computed == 2, "a parent interpolating: its two descendants each frame (%u)", s.computed);

    // Structural: added, deleted, reparented, disabled, made a prefab.
    flecs::entity added = w.entity().set<Transform>(at(0.0f, 0.0f, 5.0f)).set<MeshRenderer>({cube, {}});
    s = frame("one added");
    CHECK(!s.kept, "an addition builds the list again");
    frame("after an addition");
    flat[20].destruct();
    frame("one deleted");
    kids[0].child_of(parents[7]);
    frame("one reparented");
    flat[30].add(flecs::Disabled);
    frame("one disabled");
    flat[30].remove(flecs::Disabled);
    frame("enabled again");
    added.add(flecs::Prefab);
    frame("one made a prefab");

    // A mesh that does not resolve leaves a gap: built, every frame, until it does.
    flat[40].set<MeshRenderer>({MeshHandle{999}, {}});
    frame("a missing mesh");
    s = frame("a missing mesh, still");
    CHECK(!s.kept, "with a gap the list is built each frame");
    flat[40].set<MeshRenderer>({cube, {}});
    frame("resolved again");
    s = frame("resolved, still");
    CHECK(s.kept && s.computed == 0, "and kept again once it resolves (%u)", s.computed);

    // A mesh added to the registry: what a handle resolves to may have moved.
    addCube(assets, 4, 1.0f);
    s = frame("a mesh registered");
    CHECK(!s.kept, "a registry revision builds the list again");

    // Two views of one frame see the same list, each with its own LOD (the
    // far camera coarsens the chained cubes; checked by frame() above).
    s = frame("still, at the end");
    CHECK(s.kept && s.computed == 0, "still again: nothing computed (%u)", s.computed);
    const LodCensus far = kept.lodCensus();   // the last view: the far camera
    CHECK(far.level[1] > 0, "the far view drew the chained cubes coarser (%u at level 1)", far.level[1]);

    // The kept list subscribes: an extractor with it off made no stream.
    {
        flecs::world empty;
        SceneExtractor x;
        x.attach(empty, assets, nullptr);
        x.setRetainedTable(false);
        float v[16], p[16];
        camera(10.0f, v, p);
        x.build(empty, v, p);
        x.endFrame();
        x.build(empty, v, p);
        CHECK(changes::Streams::of(empty.c_ptr()) == nullptr, "an empty world makes no change stream");
    }

    jobs::shutdown();
    if (g_failures) {
        std::printf("\nrender_list_test: %d FAILURE(S)\n", g_failures);
        return 1;
    }
    std::printf("\nrender_list_test: all checks passed\n");
    return 0;
}
