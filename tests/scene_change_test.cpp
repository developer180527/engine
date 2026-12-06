// ── scene_change_test — the next area (WO-126) ──────────────────────────────
// engChangeScene, through the C API, in a snapshot Play as the editor runs it:
//   1. a scene loaded while Play runs goes into the simulation's world, not
//      the edited one, and Stop takes it away (BUG-0265)
//   2. a change: the scene Play started with goes, the next comes, and what
//      the game made itself stays; the next scene's navigation mesh, or none
//   3. a scene that does not load changes nothing
//   4. from a system without a query, as a game does; refused inside a query
//   5. Stop: the edited world as it was
//   6. in place, as a shipped game runs: its first scene is changed too
#include "capi/eng_internal.h"
#include "assets/cookers/scene/scene_cooker.h"
#include "components/meta_registry.h"
#include "components/name.h"
#include "components/nav_mesh.h"
#include "components/rigid_body.h"
#include "runtime/nav_bake.h"
#include "runtime/platform/headless_platform.h"
#include "runtime/runtime.h"
#include "scene/dynamic_schema.h"
#include "scene/entity_serializer.h"
#include "scene/scene_serializer.h"

#include <eng/eng_assets.h>
#include <eng/eng_nav.h>
#include <eng/eng_world.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;
namespace { int g_failures = 0; }
#define CHECK(cond, ...) do {                                       \
    if (!(cond)) { std::printf("  FAIL  " __VA_ARGS__);            \
                   std::printf("  (line %d: %s)\n", __LINE__, engGetLastErrorMessage()); \
                   ++g_failures; }                                  \
    else { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); } \
} while (0)

namespace {

flecs::entity floorIn(flecs::world& w, const char* name, bx::Vec3 at) {
    RigidBody rb;
    rb.bodyType = PhysicsBodyType::Static;
    rb.fitToMesh = false;
    rb.halfExtent = {6, 0.25f, 6};
    return w.entity().set<Name>({name}).set<Transform>(Transform{at, {0, 0, 0, 1}, {1, 1, 1}}).set<RigidBody>(rb);
}

// A scene of one floor, named `floor`, cooked to .cache/scenes/<stem>.cooked;
// with its navigation mesh baked in, or not.
bool cook(const fs::path& root, const char* stem, const char* floor, bool withNav) {
    flecs::world w;
    MetaRegistry::registerAll(w);
    floorIn(w, floor, {0, -0.25f, 0});
    if (withNav) {
        NavMesh nm;
        nav::NavService baked;
        const nav::BuildConfig cfg = navbake::configOf(nm);
        if (navbake::bake(w, cfg, {}, baked) != navbake::Result::Baked) return false;
        const std::vector<uint8_t> bytes = baked.save();
        nm.mesh = EntitySerde::dyn::base64(bytes.data(), bytes.size());
        nm.sourceHash = navbake::sourceHash(w, cfg);
        nm.polygons = baked.polygons();
        w.entity().set<Name>({"Navigation"}).set<Transform>({}).set<NavMesh>(nm);
    }
    AssetRegistry meshes; TextureRegistry textures; MaterialRegistry materials;
    AssetStorage storage{meshes, textures, materials};
    const fs::path src = root / "assets" / "scenes" / (std::string(stem) + ".scene");
    fs::create_directories(src.parent_path());
    std::ofstream(src) << SceneSerializer::saveToString(w, storage);
    const cooked_scene::Packer packer = EntitySerde::scenePacker();
    return cookSceneFile(src, root / ".cache" / "scenes" / (std::string(stem) + ".cooked"), nullptr, root, &packer);
}

bool namedIn(flecs::world& w, const char* name) {
    bool found = false;
    w.each([&](const Name& n) { found |= n.value == name; });
    return found;
}

struct ChangeFromSystem { const char* path; EngResult result = ENG_ERROR_INTERNAL; bool ran = false; };
void changeOnce(const EngSystemContext* c, const EngQueryBatch*) {
    auto* s = static_cast<ChangeFromSystem*>(c->user);
    if (s->ran) return;
    s->ran = true;
    EngScene out = 0;
    s->result = engChangeScene(c->world, s->path, &out);
}
void changeInBatch(const EngSystemContext* c, const EngQueryBatch*) {
    auto* s = static_cast<ChangeFromSystem*>(c->user);
    if (s->ran) return;
    s->ran = true;
    EngScene out = 0;
    s->result = engChangeScene(c->world, s->path, &out);
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("scene_change_test: the next area\n");
    const fs::path root = fs::temp_directory_path() / "engine_scene_change_test";
    fs::remove_all(root);
    fs::create_directories(root / "assets");
    std::ofstream(root / "project.json") << "{\"name\":\"change\",\"assetRoot\":\"assets\"}";
    CHECK(cook(root, "b", "B Floor", true) && cook(root, "c", "C Floor", false), "two areas cooked: b with its navigation, c without");

    EngineRuntime rt;
    EngineConfig cfg;
    cfg.projectRoot = root;
    cfg.defaultScene = false;
    cfg.openAssetDatabase = false;
    CHECK(rt.init(cfg, std::make_unique<HeadlessPlatform>()) && rt.hasProject(), "the project opens headless");
    rt.attachPlugins();
    engInternalHostCModules(&rt);
    flecs::world& edit = rt.ctx().ecs;
    floorIn(edit, "A Floor", {0, -0.25f, 0});
    edit.entity().set<Name>({"A Marker"}).set<Transform>(Transform{{3, 0, 3}, {0, 0, 0, 1}, {1, 1, 1}});

    std::printf("1. a scene loaded in Play\n");
    CHECK(rt.startSimulation(EngineRuntime::SimMode::Snapshot), "Play, in a snapshot");
    EngWorld* w = engInternalAcquireKitWorld(&rt, rt.simWorld());
    CHECK(engGetLoadedSceneCount(w) == 1, "the scene Play started with is a loaded scene (%u)", engGetLoadedSceneCount(w));
    EngScene b = 0;
    CHECK(engLoadScene(w, "scenes/b.cooked", &b) == ENG_OK && engFindEntity(w, "B Floor"), "b loads into the game's world");
    CHECK(!namedIn(edit, "B Floor"), "and not into the edited world");
    engInternalReleaseKitWorld(w);
    rt.stopSimulation();
    CHECK(!namedIn(edit, "B Floor") && namedIn(edit, "A Floor") && rt.sceneService().activeSceneCount() == 0,
          "Stop: gone with the game's world, the edited world as it was");

    std::printf("2. a change\n");
    CHECK(rt.startSimulation(EngineRuntime::SimMode::Snapshot), "Play again");
    w = engInternalAcquireKitWorld(&rt, rt.simWorld());
    EngEntity hero = 0;
    CHECK(engCreateEntity(w, "Hero", &hero) == ENG_OK, "the game makes its player");
    CHECK(engNavBuild(w, nullptr) == ENG_OK && engNavReady(w), "and bakes a mesh from a's floor");
    EngScene c = 0;
    CHECK(engChangeScene(w, "scenes/c.cooked", &c) == ENG_OK && c, "change to c");
    CHECK(!engFindEntity(w, "A Floor") && !engFindEntity(w, "A Marker") && engFindEntity(w, "C Floor"),
          "a's entities are gone, c's are there");
    CHECK(engIsEntityAlive(w, hero) && engGetLoadedSceneCount(w) == 1, "the player stays; one scene loaded");
    CHECK(!engNavReady(w), "c has no navigation mesh: none (a's ground is gone)");
    CHECK(engChangeScene(w, "scenes/b.cooked", &b) == ENG_OK && engFindEntity(w, "B Floor") && !engFindEntity(w, "C Floor"),
          "change to b: c's floor gone, b's there");
    CHECK(engNavReady(w) && engIsEntityAlive(w, hero), "b's navigation mesh is the world's; the player still stays");

    std::printf("3. a scene that does not load\n");
    EngScene none = 0;
    CHECK(engChangeScene(w, "scenes/missing.cooked", &none) == ENG_ERROR_NOT_FOUND && none == 0, "NOT_FOUND");
    CHECK(engFindEntity(w, "B Floor") && engGetLoadedSceneCount(w) == 1 && engNavReady(w), "and nothing changed");
    CHECK(engChangeScene(w, nullptr, &none) == ENG_ERROR_INVALID_ARGUMENT && engChangeScene(w, "scenes/c.cooked", nullptr) == ENG_ERROR_INVALID_ARGUMENT,
          "no path, or no out: INVALID_ARGUMENT");

    std::printf("4. from a system\n");
    ChangeFromSystem plain{"scenes/c.cooked"};
    EngSystemDesc sd = ENG_INIT(EngSystemDesc);
    sd.phase = ENG_PHASE_FIXED_UPDATE;
    sd.name = "test.change";
    sd.fn = changeOnce;
    sd.user = &plain;
    EngSystem sys = 0;
    CHECK(engCreateSystem(w, &sd, &sys) == ENG_OK, "a system without a query");
    rt.tickNoRender(1.0f / 30.0f);
    CHECK(plain.ran && plain.result == ENG_OK && engFindEntity(w, "C Floor") && !engFindEntity(w, "B Floor"),
          "changes the scene in its step");
    engDestroySystem(w, sys);
    ChangeFromSystem inBatch{"scenes/b.cooked"};
    const EngComponent transform = engFindComponent(w, "core.Transform");
    const EngQueryTerm term = ENG_TERM(transform, ENG_ACCESS_READ, EngTransform);
    EngQueryDesc qd = ENG_INIT(EngQueryDesc);
    qd.terms = &term;
    qd.term_count = 1;
    EngQuery q = 0;
    engCreateQuery(w, &qd, &q);
    sd.name = "test.change_in_batch";
    sd.query = q;
    sd.fn = changeInBatch;
    sd.user = &inBatch;
    CHECK(engCreateSystem(w, &sd, &sys) == ENG_OK, "a system with a query");
    rt.tickNoRender(1.0f / 30.0f);
    CHECK(inBatch.ran && inBatch.result == ENG_ERROR_REFUSED && engFindEntity(w, "C Floor"), "is refused inside its batch, and nothing changed");
    engDestroySystem(w, sys);
    engDestroyQuery(w, q);
    engInternalReleaseKitWorld(w);

    std::printf("5. Stop\n");
    rt.stopSimulation();
    CHECK(namedIn(edit, "A Floor") && namedIn(edit, "A Marker") && !namedIn(edit, "C Floor") && !namedIn(edit, "Hero"),
          "the edited world as it was");

    std::printf("6. in place, as a shipped game\n");
    edit.delete_with<Name>();
    const uint32_t first = rt.sceneService().loadScene("scenes/c.cooked");
    CHECK(first && rt.startSimulation(EngineRuntime::SimMode::InPlace), "its first scene, then the simulation");
    w = engInternalAcquireKitWorld(&rt, rt.simWorld());
    CHECK(engChangeScene(w, "scenes/b.cooked", &b) == ENG_OK && engFindEntity(w, "B Floor") && !engFindEntity(w, "C Floor"),
          "changed: the first scene gone, the next there");
    engInternalReleaseKitWorld(w);
    rt.stopSimulation();
    rt.shutdown();

    if (!g_failures) fs::remove_all(root);
    std::printf("\nscene_change_test: %s\n", g_failures ? "FAIL" : "all passed");
    return g_failures ? 1 : 0;
}
