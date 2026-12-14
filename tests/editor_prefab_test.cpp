// ── editor_prefab_test — the editor's prefab commands, headless (WO-126) ────
// Through EditorSession, as a front end runs them:
//   1. Create Prefab: the selection's tree as a file, and an instance of it
//   2. place it twice more, one undo step each
//   3. one copy changes a field; another's edit, applied, reaches every copy
//      under each copy's own fields
//   4. Revert: a copy back to its file, keeping its place and name
//   5. Duplicate: a copy of an instance is an instance of its own
//   6. saved and opened again, each copy as it was
#include "components/light.h"
#include "components/prefab_link.h"
#include "editor/core/session.h"
#include "project/project_scaffold.h"
#include "runtime/platform/headless_platform.h"
#include "assets/prefab.h"

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;
namespace { int g_failures = 0; }

#define CHECK(cond, ...) do {                                                       \
    if (!(cond)) { std::printf("  FAIL  " __VA_ARGS__); std::printf("  (line %d)\n", __LINE__); ++g_failures; } \
    else { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); }            \
} while (0)

namespace {

flecs::entity byName(flecs::world& w, const std::string& name) {
    flecs::entity found;
    w.each([&](flecs::entity e, const Name& n) { if (!found && n.value == name) found = e; });
    return found;
}
// The lamp under an instance's root.
flecs::entity lampOf(flecs::entity root) {
    flecs::entity lamp;
    if (root.is_alive()) root.children([&](flecs::entity c) { if (c.has<Light>()) lamp = c; });
    return lamp;
}
int instancesOf(flecs::world& w, const std::string& path) {
    int n = 0;
    w.each([&](flecs::entity e, const PrefabInstance& pi) {
        if (pi.path == path && pfe::instanceRoot(w, e) == e) ++n;
    });
    return n;
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("editor_prefab_test\n");
    const fs::path root = fs::temp_directory_path() / "engine_editor_prefab_test";
    fs::remove_all(root);
    std::string error;
    if (!project::create(root, "Prefabs", "basic3d", error)) {
        std::printf("  FAIL  the project could not be made: %s\n", error.c_str());
        return 1;
    }
    EngineRuntime rt;
    EngineConfig cfg;
    cfg.projectRoot = root;
    cfg.defaultScene = false;
    CHECK(rt.init(cfg, std::make_unique<HeadlessPlatform>()) && rt.hasProject(), "the project opens headless");
    const std::string path = "assets/prefabs/Door.prefab";
    {
        EditorSession s(rt, nullptr);
        s.setRegistry(&rt.assetLib());
        s.setProjectRoot(rt.project().projectRoot);
        s.init();
        s.setProject(rt.project());
        flecs::world& w = rt.ctx().ecs;
        EditorState& ed = s.editor();

        std::printf("1. create\n");
        const flecs::entity door = w.entity().set<Name>({"Door"}).set<Transform>(Transform{{3, 0, 0}, {0, 0, 0, 1}, {1, 1, 1}});
        Light l; l.type = LightType::Point; l.intensity = 3.0f; l.range = 10.0f;
        w.entity().set<Name>({"Lamp"}).set<Transform>(Transform{{0, 2, 0}, {0, 0, 0, 1}, {1, 1, 1}}).set<Light>(l)
            .child_of(door);
        ensureEntityId(door);
        const uint64_t doorId = EntitySerde::stableIdOf(door);
        ed.selected = door;
        CHECK(s.runCommand(cmd::CreatePrefab), "Create Prefab runs");
        CHECK(fs::exists(root / path), "the file is written: %s", path.c_str());
        const flecs::entity d1 = findById(w, doorId);
        CHECK(d1.is_alive() && d1.has<PrefabInstance>() && d1.get<Transform>().position.x == 3.0f,
              "the door is now an instance of it, where it was, with the id it had");
        CHECK(lampOf(d1).is_alive() && lampOf(d1).has<PrefabPart>() && ed.selected == d1,
              "its lamp a part of it, the door still selected");

        std::printf("2. place\n");
        const bx::Vec3 at2{10, 0, 0}, at3{20, 0, 0};
        const flecs::entity d2 = s.placePrefab(path, &at2);
        const flecs::entity d3 = s.placePrefab(path, &at3);
        CHECK(d2 && d3 && instancesOf(w, path) == 3, "placed twice: three instances");
        CHECK(d2.get<Name>().value == "Door (2)" && d3.get<Transform>().position.x == 20.0f && ed.selected == d3,
              "named apart, where they were put, the last selected");
        CHECK(lampOf(d3).is_alive() && lampOf(d3).get<Light>().intensity == 3.0f, "each with the file's lamp");
        const uint64_t d3Id = EntitySerde::stableIdOf(d3);
        ed.undoStack.undo(w);
        CHECK(!findById(w, d3Id).is_alive() && instancesOf(w, path) == 2, "undo takes the last one away, tree and all");
        ed.undoStack.redo(w);
        CHECK(findById(w, d3Id).is_alive() && lampOf(findById(w, d3Id)).is_alive(), "redo brings it back");

        std::printf("3. override and apply\n");
        const uint64_t d2Id = EntitySerde::stableIdOf(d2);
        lampOf(findById(w, d2Id)).get_mut<Light>().intensity = 9.0f;        // the second's own
        flecs::entity lamp3 = lampOf(findById(w, d3Id));
        lamp3.get_mut<Light>().range = 30.0f;                                // the third's edit...
        ed.selected = lamp3;
        CHECK(s.runCommand(cmd::ApplyPrefab), "...applied to the prefab");
        const Light* a1 = lampOf(findById(w, doorId)).try_get<Light>();
        const Light* a2 = lampOf(findById(w, d2Id)).try_get<Light>();
        const Light* a3 = lampOf(findById(w, d3Id)).try_get<Light>();
        CHECK(a1 && a1->range == 30.0f && a1->intensity == 3.0f, "the first door's lamp has the new range");
        CHECK(a2 && a2->range == 30.0f && a2->intensity == 9.0f, "the second's too, and keeps its own intensity");
        CHECK(a3 && a3->range == 30.0f, "the third's as it was");
        CHECK(findById(w, d2Id).get<Transform>().position.x == 10.0f && findById(w, doorId).get<Transform>().position.x == 3.0f,
              "each where it was");
        CHECK(ed.selected.is_alive() && ed.selected.has<Light>(), "the selection follows its entity through the rebuild");

        std::printf("4. revert\n");
        ed.selected = findById(w, d2Id);
        CHECK(s.runCommand(cmd::RevertPrefab), "Revert to Prefab runs");
        const Light* r2 = lampOf(findById(w, d2Id)).try_get<Light>();
        CHECK(r2 && r2->intensity == 3.0f && r2->range == 30.0f, "the second's lamp is the file's again");
        CHECK(findById(w, d2Id).get<Transform>().position.x == 10.0f && findById(w, d2Id).get<Name>().value == "Door (2)",
              "where it was, named as it was");

        std::printf("5. duplicate\n");
        ed.selected = findById(w, d2Id);
        CHECK(s.runCommand(cmd::Duplicate), "Duplicate runs");
        const flecs::entity d4 = ed.selected;
        CHECK(d4 != findById(w, d2Id) && pfe::instanceRoot(w, d4) == d4 && instancesOf(w, path) == 4,
              "the copy of an instance is an instance of its own");
        const flecs::entity lamp4 = lampOf(d4);
        CHECK(lamp4.is_alive() && lamp4.get<PrefabPart>().root == EntitySerde::stableIdOf(d4) &&
                  EntitySerde::stableIdOf(lamp4) == prefab::partId(EntitySerde::stableIdOf(d4), lamp4.get<PrefabPart>().source),
              "its lamp is its part, with the id its root gives it");
        lamp4.get_mut<Light>().intensity = 7.0f;
        d4.get_mut<Transform>().position = {40, 0, 0};

        std::printf("6. saved and opened again\n");
        s.saveScene();
    }
    {
        // The scene on disk: each door one entry.
        std::ifstream f(root / rt.project().lastScene);
        const nlohmann::json scene = nlohmann::json::parse(f);
        int entries = 0, parts = 0;
        for (const nlohmann::json& e : scene["entities"]) {
            if (e.contains("prefab")) ++entries;
            if (e.contains("prefabPart")) ++parts;
        }
        CHECK(entries == 4 && parts == 0, "saved: 4 door entries, no parts (%d, %d)", entries, parts);
    }
    {
        EditorSession s(rt, nullptr);
        s.setRegistry(&rt.assetLib());
        s.setProjectRoot(rt.project().projectRoot);
        s.init();
        rt.ctx().ecs.delete_with<Name>();
        s.reloadScene();
        flecs::world& w = rt.ctx().ecs;
        CHECK(instancesOf(w, path) == 4, "opened again: four doors (%d)", instancesOf(w, path));
        const flecs::entity d4 = byName(w, "Door (4)");
        const Light* l4 = d4 ? lampOf(d4).try_get<Light>() : nullptr;
        CHECK(d4 && d4.get<Transform>().position.x == 40.0f && l4 && l4->intensity == 7.0f && l4->range == 30.0f,
              "the duplicate where it was put, its own intensity, the prefab's range");
        const flecs::entity d2 = byName(w, "Door (2)");
        CHECK(d2 && lampOf(d2).get<Light>().intensity == 3.0f, "the reverted one as the file has it");
    }

    rt.shutdown();   // lets go of the project's files: Windows deletes no open file
    fs::remove_all(root);
    if (g_failures) {
        std::printf("\neditor_prefab_test: %d FAILURE(S)\n", g_failures);
        return 1;
    }
    std::printf("\neditor_prefab_test: all passed\n");
    return 0;
}
