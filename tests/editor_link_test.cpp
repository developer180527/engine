// ── editor_link_test — a field naming another entity, kept (WO-126) ────────
// "This key opens that door": a kit component (engRegisterComponent) with an
// ENG_FIELD_ENTITY field, edited as the inspector edits it (editor/core/
// entity_link.h), through EditorSession, headless:
//   1. set: one undo step; undo empties it, redo points it at the door again
//   2. duplicate the key: the copy opens the same door
//   3. duplicate a gate whose own lever names it: the copy's lever names the
//      copy, not the first gate
//   4. a prefab of that gate, placed twice: each lever names its own gate
//   5. saved and opened again, every link as it was
#include "capi/eng_internal.h"
#include "components/prefab_link.h"
#include "editor/core/entity_link.h"
#include "editor/core/session.h"
#include "project/project_scaffold.h"
#include "runtime/platform/headless_platform.h"

#include <eng/eng_world.h>

#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>

namespace fs = std::filesystem;
namespace { int g_failures = 0; }

#define CHECK(cond, ...) do {                                                       \
    if (!(cond)) { std::printf("  FAIL  " __VA_ARGS__); std::printf("  (line %d)\n", __LINE__); ++g_failures; } \
    else { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); }            \
} while (0)

namespace {

struct DoorKey {
    EngEntity door;
    int32_t uses;
    int32_t pad;
};
constexpr const char* kKey = "test.Key";

flecs::entity_t g_key = 0;   // the component's flecs id

flecs::entity byName(flecs::world& w, const std::string& name) {
    flecs::entity found;
    w.each([&](flecs::entity e, const Name& n) { if (!found && n.value == name) found = e; });
    return found;
}
// What e's key opens: empty if it has none or names nothing alive.
flecs::entity opens(flecs::entity e) {
    if (!e || !e.is_alive() || !ecs_has_id(e.world().c_ptr(), e.id(), g_key)) return {};
    flecs::world w = e.world();
    return elink::target(w, static_cast<const uint8_t*>(ecs_get_id(w.c_ptr(), e.id(), g_key)) + offsetof(DoorKey, door));
}
flecs::entity leverOf(flecs::entity gate) {
    flecs::entity lever;
    if (gate && gate.is_alive()) gate.children([&](flecs::entity c) { if (ecs_has_id(c.world().c_ptr(), c.id(), g_key)) lever = c; });
    return lever;
}
bool link(EditorState& ed, flecs::entity from, flecs::entity to) {
    return elink::set(ed, from, kKey, g_key, offsetof(DoorKey, door), to, "Link door");
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("editor_link_test\n");
    const fs::path root = fs::temp_directory_path() / "engine_editor_link_test";
    fs::remove_all(root);
    std::string error;
    if (!project::create(root, "Links", "basic3d", error)) {
        std::printf("  FAIL  the project could not be made: %s\n", error.c_str());
        return 1;
    }
    EngineRuntime rt;
    EngineConfig cfg;
    cfg.projectRoot = root;
    cfg.defaultScene = false;
    CHECK(rt.init(cfg, std::make_unique<HeadlessPlatform>()) && rt.hasProject(), "the project opens headless");
    flecs::world& w = rt.ctx().ecs;
    EngWorld* kit = engInternalAcquireKitWorld(&rt, w);
    {
        const EngFieldDesc fields[] = {
            {"door", ENG_FIELD_ENTITY, offsetof(DoorKey, door), 1, 0},
            {"uses", ENG_FIELD_I32, offsetof(DoorKey, uses), 1, 0},
        };
        EngComponentDesc d = ENG_INIT(EngComponentDesc);
        d.name = kKey;
        d.size = sizeof(DoorKey);
        d.align = alignof(DoorKey);
        d.fields = fields;
        d.field_count = 2;
        EngComponent c = 0;
        CHECK(engRegisterComponent(kit, &d, &c) == ENG_OK, "a kit's key, naming a door");
        g_key = engInternalComponentId(kit, c);
    }
    const std::string path = "assets/prefabs/Gate.prefab";
    {
        EditorSession s(rt, nullptr);
        s.setRegistry(&rt.assetLib());
        s.setProjectRoot(rt.project().projectRoot);
        s.init();
        s.setProject(rt.project());
        EditorState& ed = s.editor();

        std::printf("1. set\n");
        const flecs::entity door = w.entity().set<Name>({"Door"}).set<Transform>(Transform{{0, 0, 5}, {0, 0, 0, 1}, {1, 1, 1}});
        const flecs::entity key = w.entity().set<Name>({"Key"}).set<Transform>(Transform{{2, 0, 0}, {0, 0, 0, 1}, {1, 1, 1}});
        ecs_add_id(w.c_ptr(), key.id(), g_key);
        const int steps0 = ed.undoStack.stepsDone();
        CHECK(link(ed, key, door) && opens(key) == door, "the key opens the door");
        CHECK(ed.undoStack.stepsDone() == steps0 + 1 && door.has<EntityId>(), "one undo step, the door given an id");
        CHECK(!link(ed, key, door) && ed.undoStack.stepsDone() == steps0 + 1, "set to what it is: nothing, no step");
        ed.undoStack.undo(w);
        CHECK(!opens(key), "undo: it opens nothing");
        ed.undoStack.redo(w);
        CHECK(opens(key) == door, "redo: the door again");

        std::printf("2. duplicate the key\n");
        ed.selected = key;
        CHECK(s.runCommand(cmd::Duplicate) && ed.selected != key, "Duplicate runs");
        const flecs::entity key2 = ed.selected;
        CHECK(opens(key2) == door, "the copy opens the same door");

        std::printf("3. duplicate a gate whose lever names it\n");
        const flecs::entity gate = w.entity().set<Name>({"Gate"}).set<Transform>(Transform{{10, 0, 0}, {0, 0, 0, 1}, {1, 1, 1}});
        const flecs::entity lever = w.entity().set<Name>({"Lever"}).set<Transform>(Transform{{1, 1, 0}, {0, 0, 0, 1}, {1, 1, 1}})
            .child_of(gate);
        ecs_add_id(w.c_ptr(), lever.id(), g_key);
        CHECK(link(ed, lever, gate) && opens(lever) == gate, "the lever opens its gate");
        ed.selected = gate;
        CHECK(s.runCommand(cmd::Duplicate), "Duplicate the gate");
        const flecs::entity gate2 = ed.selected;
        CHECK(gate2 != gate && leverOf(gate2) && opens(leverOf(gate2)) == gate2,
              "the copy's lever opens the copy");
        CHECK(opens(lever) == gate, "the first lever still opens the first gate");

        std::printf("4. a prefab of the gate\n");
        ed.selected = gate;
        CHECK(s.runCommand(cmd::CreatePrefab) && fs::exists(root / path), "Create Prefab: %s", path.c_str());
        const bx::Vec3 at3{20, 0, 0}, at4{30, 0, 0};
        const flecs::entity gate3 = s.placePrefab(path, &at3);
        const flecs::entity gate4 = s.placePrefab(path, &at4);
        CHECK(gate3 && gate4 && opens(leverOf(gate3)) == gate3 && opens(leverOf(gate4)) == gate4,
              "placed twice: each lever opens its own gate");
        CHECK(opens(leverOf(byName(w, "Gate"))) == byName(w, "Gate"), "and the gate it was made from, its own");

        std::printf("5. saved and opened again\n");
        s.saveScene();
    }
    {
        EditorSession s(rt, nullptr);
        s.setRegistry(&rt.assetLib());
        s.setProjectRoot(rt.project().projectRoot);
        s.init();
        w.delete_with<Name>();
        s.reloadScene();
        const flecs::entity door = byName(w, "Door");
        CHECK(door && opens(byName(w, "Key")) == door && opens(byName(w, "Key (2)")) == door,
              "both keys open the door");
        int gates = 0, own = 0;
        w.each([&](flecs::entity e, const Name& n) {
            if (n.value.rfind("Gate", 0) != 0 || e.parent()) return;
            ++gates;
            own += opens(leverOf(e)) == e;
        });
        CHECK(gates == 4 && own == 4, "four gates, each lever opening its own (%d of %d)", own, gates);
    }

    engInternalReleaseKitWorld(kit);
    rt.shutdown();   // lets go of the project's files: Windows deletes no open file
    fs::remove_all(root);
    if (g_failures) {
        std::printf("\neditor_link_test: %d FAILURE(S)\n", g_failures);
        return 1;
    }
    std::printf("\neditor_link_test: all passed\n");
    return 0;
}
