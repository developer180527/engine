// ── scene_made_test — made by code, never saved; authored, saved (WO-142) ───
//   (the demo grid, made too, is built only with a GPU: runtime_boot.cpp)
//   1. the editor's world: the C API (an editor tool) and the editor's own
//      commands make authored entities, saved
//   2. Play: engCreateEntity, engCloneEntity, engSpawnPrefab make made ones,
//      and what is under them is made; the scene's own stay authored
//   3. a save and the Play snapshot of the game's world leave the made out
//   4. taking the mark off (as last_rotor_export_town does) saves it
//   5. Play in place: what game code made stays made after Stop
#include "assets/cooked_scene.h"
#include "capi/eng_internal.h"
#include "components/made.h"
#include "components/name.h"
#include "core/transform.h"
#include "runtime/platform/headless_platform.h"
#include "runtime/runtime.h"
#include "scene/scene_serializer.h"

#include <eng/eng_world.h>

#include <assetlib/scene_asset.h>
#include <nlohmann/json.hpp>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>

namespace fs = std::filesystem;
namespace { int g_failures = 0; }
#define CHECK(cond, ...) do {                                     \
    if (!(cond)) { std::printf("  FAIL  " __VA_ARGS__); std::printf("  (line %d)\n", __LINE__); ++g_failures; } \
    else { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); } \
} while (0)

namespace {

std::set<std::string> namesIn(const nlohmann::json& scene) {
    std::set<std::string> out;
    if (scene.contains("entities"))
        for (const auto& e : scene["entities"]) out.insert(e.value("name", std::string("?")));
    return out;
}
std::set<std::string> saved(const fs::path& file, flecs::world& w, EngineRuntime& rt) {
    if (!SceneSerializer::save(file, w, rt.ctx().assets)) return {"(the save failed)"};
    std::ifstream f(file);
    return namesIn(nlohmann::json::parse(f, nullptr, false));
}
std::set<std::string> snapshot(flecs::world& w, EngineRuntime& rt) {
    AssetStorage storage{rt.ctx().assets, rt.ctx().textures, rt.ctx().materials, rt.ctx().skeletons, rt.ctx().clips};
    return namesIn(nlohmann::json::parse(SceneSerializer::saveToString(w, storage), nullptr, false));
}
flecs::entity placed(flecs::world& w, EngEntity id) {
    flecs::entity e(w, id);
    e.set<Transform>(Transform{});
    return e;
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("scene_made_test: made by code, never saved\n");
    const fs::path root = fs::temp_directory_path() / "engine_scene_made_test";
    fs::remove_all(root);
    fs::create_directories(root / "assets");
    fs::create_directories(root / ".cache/prefabs");
    std::ofstream(root / "project.json") << "{\"name\":\"made\",\"assetRoot\":\"assets\"}";
    {   // a template with a child, for 2
        const nlohmann::json crate = {{"prefab", 1}, {"entities", {
            {{"id", 0x5eed000000000011ull}, {"name", "Crate"}, {"transform", nlohmann::json::object()}},
            {{"id", 0x5eed000000000012ull}, {"parentId", 0x5eed000000000011ull}, {"name", "Lid"},
             {"transform", nlohmann::json::object()}}}}};
        assetlib::SceneAsset cooked;
        cooked_scene::encode(crate, cooked);
        CHECK(assetlib::saveScene(cooked, root / ".cache/prefabs/Crate.cooked"), "a cooked template written");
    }

    EngineRuntime rt;
    EngineConfig cfg;
    cfg.projectRoot = root;
    cfg.defaultScene = false;
    cfg.openAssetDatabase = false;
    CHECK(rt.init(cfg, std::make_unique<HeadlessPlatform>()) && rt.hasProject(), "the project opens headless");
    rt.attachPlugins();
    engInternalHostCModules(&rt);
    flecs::world& edit = rt.ctx().ecs;
    const fs::path file = root / "made.scene";

    CHECK(saved(file, edit, rt).empty(), "a save of a world with nothing in it has no entity");

    std::printf("1. the editor's world: authored\n");
    EngWorld* w = engInternalAcquireKitWorld(&rt, edit);
    flecs::entity hand = edit.entity().set<Name>({"By Hand"}).set<Transform>(Transform{});
    EngEntity tool = 0;
    CHECK(engCreateEntity(w, "By Tool", &tool) == ENG_OK && !isMade(placed(edit, tool)),
          "engCreateEntity there (an editor tool's): authored");
    CHECK(!isMade(hand), "as the editor's own commands make it: authored");
    CHECK(saved(file, edit, rt) == std::set<std::string>({"By Hand", "By Tool"}), "both saved");
    engInternalReleaseKitWorld(w);

    std::printf("2. Play: game code's entities are made\n");
    CHECK(rt.startSimulation(EngineRuntime::SimMode::Snapshot), "Play, in a snapshot");
    flecs::world& sim = rt.simWorld();
    w = engInternalAcquireKitWorld(&rt, sim);
    EngEntity code = 0, clone = 0, crate = 0;
    CHECK(engCreateEntity(w, "By Code", &code) == ENG_OK && placed(sim, code).has<Made>(), "engCreateEntity: made");
    const EngEntity handCopy = engFindEntity(w, "By Hand");
    CHECK(handCopy && !isMade(flecs::entity(sim, handCopy)), "the scene's own, copied into Play: authored");
    CHECK(engCloneEntity(w, handCopy, "Clone Of Hand", &clone) == ENG_OK && flecs::entity(sim, clone).has<Made>(),
          "engCloneEntity of an authored entity: made");
    flecs::entity under = sim.entity().set<Name>({"Under Code"}).set<Transform>(Transform{}).child_of(flecs::entity(sim, code));
    CHECK(isMade(under) && !under.has<Made>(), "under something made: made");
    CHECK(engSpawnPrefab(w, "prefabs/Crate.cooked", &crate) == ENG_OK && crate, "engSpawnPrefab gives a root");
    int parts = 0, partsMade = 0;
    sim.each([&](flecs::entity e, const Name&) {
        if (crate && e.target(flecs::ChildOf) == flecs::entity(sim, crate)) { ++parts; partsMade += isMade(e); }
    });
    CHECK(crate && flecs::entity(sim, crate).has<Made>() && parts == 1 && partsMade == 1,
          "the prefab's copy is made, and its part (%d of %d)", partsMade, parts);

    std::printf("3. a save and the Play snapshot leave the made out\n");
    const std::set<std::string> scene = {"By Hand", "By Tool"};
    CHECK(saved(root / "play.scene", sim, rt) == scene, "a save of the game's world: the scene's two, nothing game code made");
    CHECK(snapshot(sim, rt) == scene, "a snapshot of it: the same two");

    std::printf("4. the mark taken off (last_rotor_export_town)\n");
    flecs::entity(sim, code).remove<Made>();
    CHECK(saved(root / "play.scene", sim, rt) == std::set<std::string>({"By Hand", "By Tool", "By Code", "Under Code"}),
          "authored now: saved, and what is under it");
    engInternalReleaseKitWorld(w);
    rt.stopSimulation();
    CHECK(saved(file, edit, rt) == scene, "Stop: the editor's world as it was");

    std::printf("5. Play in place: what game code made stays made after Stop\n");
    CHECK(rt.startSimulation(EngineRuntime::SimMode::InPlace), "Play, in place");
    w = engInternalAcquireKitWorld(&rt, rt.simWorld());
    EngEntity left = 0;
    CHECK(engCreateEntity(w, "Left Over", &left) == ENG_OK, "game code makes one in the editor's world");
    placed(rt.simWorld(), left);
    engInternalReleaseKitWorld(w);
    rt.stopSimulation();
    CHECK(flecs::entity(edit, left).is_alive() && saved(file, edit, rt) == scene, "after Stop it is there, and not saved");

    rt.shutdown();
    fs::remove_all(root);

    std::printf("%s (%d failure%s)\n", g_failures ? "FAILED" : "passed", g_failures, g_failures == 1 ? "" : "s");
    return g_failures ? 1 : 0;
}
