// ── editor_nav_test — Bake Navigation, kept with the scene (WO-125, WO-126) ──
// The editor bakes a scene's navigation mesh from its static bodies and keeps
// it in the scene's NavMesh (editor/core/nav_tools.h), through EditorSession,
// headless:
//   1. Edit > Bake Navigation: an entity "Navigation" with a mesh, one undo
//      step; undo takes it away, redo brings it back
//   2. what counts: a sensor is left out, a dynamic body too
//   3. stale: moving a static body makes the mesh stale, moving a dynamic one
//      does not; a bake again is one step, and its undo is stale again
//   4. saved and opened again: the same mesh
//   5. a simulation starts with it: a path round the pillar, through the
//      sensor, with no engNavBuild
#include "components/nav_mesh.h"
#include "components/rigid_body.h"
#include "editor/core/nav_tools.h"
#include "editor/core/session.h"
#include "project/project_scaffold.h"
#include "runtime/platform/headless_platform.h"

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>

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
flecs::entity body(flecs::world& w, const char* name, bx::Vec3 at, bx::Vec3 half, PhysicsBodyType type, bool sensor = false) {
    RigidBody rb;
    rb.bodyType = type;
    rb.fitToMesh = false;
    rb.sensor = sensor;
    rb.halfExtent = half;
    return w.entity().set<Name>({name}).set<Transform>(Transform{at, {0, 0, 0, 1}, {1, 1, 1}}).set<RigidBody>(rb);
}
void moveTo(flecs::entity e, bx::Vec3 at) {
    Transform t = e.get<Transform>();
    t.position = at;
    e.set<Transform>(t);
}
std::string meshOf(flecs::world& w) {
    const flecs::entity e = navt::find(w);
    return e ? e.get<NavMesh>().mesh : std::string{};
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("editor_nav_test\n");
    const fs::path root = fs::temp_directory_path() / "engine_editor_nav_test";
    fs::remove_all(root);
    std::string error;
    if (!project::create(root, "Navigation", "basic3d", error)) {
        std::printf("  FAIL  the project could not be made: %s\n", error.c_str());
        return 1;
    }
    EngineRuntime rt;
    EngineConfig cfg;
    cfg.projectRoot = root;
    cfg.defaultScene = false;
    CHECK(rt.init(cfg, std::make_unique<HeadlessPlatform>()) && rt.hasProject(), "the project opens headless");
    flecs::world& w = rt.ctx().ecs;
    std::string baked;
    {
        EditorSession s(rt, nullptr);
        s.setRegistry(&rt.assetLib());
        s.setProjectRoot(rt.project().projectRoot);
        s.init();
        s.setProject(rt.project());
        EditorState& ed = s.editor();
        w.delete_with<RigidBody>();   // the template's own bodies: this test lays out its own

        std::printf("1. Bake Navigation\n");
        const int steps0 = ed.undoStack.stepsDone();
        CHECK(s.runCommand(cmd::BakeNavigation) && !navt::find(w), "with no static body: nothing, no entity");
        CHECK(ed.undoStack.stepsDone() == steps0, "and no undo step");
        body(w, "Ground", {0, -0.25f, 0}, {10, 0.25f, 10}, PhysicsBodyType::Static);
        const flecs::entity pillar = body(w, "Pillar", {0, 1.5f, 0}, {1, 1.5f, 1}, PhysicsBodyType::Static);
        const flecs::entity sensor = body(w, "Sensor", {5, 1.5f, 0}, {1.5f, 1.5f, 1.5f}, PhysicsBodyType::Static, true);
        const flecs::entity crate = body(w, "Crate", {-5, 0.5f, 5}, {0.5f, 0.5f, 0.5f}, PhysicsBodyType::Dynamic);
        CHECK(s.runCommand(cmd::BakeNavigation), "Bake Navigation runs");
        flecs::entity nav = navt::find(w);
        CHECK(nav && nav.has<Name>() && nav.get<Name>().value == "Navigation" && ed.selected == nav,
              "an entity \"Navigation\", selected");
        baked = meshOf(w);
        CHECK(!baked.empty() && nav.get<NavMesh>().polygons > 0 && !navt::stale(w, nav.get<NavMesh>()),
              "a mesh of %d polygons, not stale", nav ? nav.get<NavMesh>().polygons : 0);
        CHECK(ed.undoStack.stepsDone() == steps0 + 1 && ed.sceneDirty, "one undo step, the scene changed");
        ed.undoStack.undo(w);
        CHECK(!navt::find(w), "undo: no navigation");
        ed.undoStack.redo(w);
        CHECK(meshOf(w) == baked, "redo: the same mesh");

        std::printf("2. what counts\n");
        nav = navt::find(w);
        RigidBody rb = sensor.get<RigidBody>();
        rb.sensor = false;
        sensor.set<RigidBody>(rb);
        CHECK(navt::stale(w, nav.get<NavMesh>()), "the sensor made solid: stale (a sensor was left out)");
        rb.sensor = true;
        sensor.set<RigidBody>(rb);
        CHECK(!navt::stale(w, nav.get<NavMesh>()), "a sensor again: not stale");

        std::printf("3. stale\n");
        moveTo(crate, {-6, 0.5f, 6});
        CHECK(!navt::stale(w, nav.get<NavMesh>()), "a dynamic body moved: not stale");
        moveTo(pillar, {0, 1.5f, 2});
        CHECK(navt::stale(w, nav.get<NavMesh>()), "a static body moved: stale");
        const int steps1 = ed.undoStack.stepsDone();
        CHECK(s.runCommand(cmd::BakeNavigation) && navt::find(w) == nav, "baked again: the same entity");
        CHECK(!navt::stale(w, nav.get<NavMesh>()) && meshOf(w) != baked && ed.undoStack.stepsDone() == steps1 + 1,
              "not stale, a new mesh, one undo step");
        ed.undoStack.undo(w);
        CHECK(meshOf(w) == baked && navt::stale(w, nav.get<NavMesh>()), "undo: the old mesh, stale again");
        moveTo(pillar, {0, 1.5f, 0});
        CHECK(!navt::stale(w, nav.get<NavMesh>()), "the pillar back: the old mesh is right again");

        std::printf("4. saved\n");
        s.saveScene();
    }
    {
        EditorSession s(rt, nullptr);
        s.setRegistry(&rt.assetLib());
        s.setProjectRoot(rt.project().projectRoot);
        s.init();
        w.delete_with<Name>();
        s.reloadScene();
        const flecs::entity nav = navt::find(w);
        CHECK(nav && meshOf(w) == baked && !navt::stale(w, nav.get<NavMesh>()), "opened again: the same mesh, not stale");

        std::printf("5. a simulation starts with it\n");
        rt.navMesh().clear();
        CHECK(rt.startSimulation(EngineRuntime::SimMode::Snapshot) && rt.navMesh().ready(),
              "started: the navigation mesh is loaded, no bake");
        CHECK(rt.navMesh().polygons() == nav.get<NavMesh>().polygons, "the scene's (%d polygons)", rt.navMesh().polygons());
        float path[3 * 32];
        const float a[3] = {-8, 0, 0}, b[3] = {8, 0, 0};
        const int round = rt.navMesh().findPath(a, b, path, 32);
        bool skirts = false;
        for (int i = 1; i + 1 < round; ++i) skirts |= std::fabs(path[3 * i + 2]) > 1.0f;
        CHECK(round >= 3 && skirts, "a path round the pillar (%d points)", round);
        const float c[3] = {5, 0, -8}, d[3] = {5, 0, 8};
        CHECK(rt.navMesh().findPath(c, d, path, 32) == 2, "and straight through the sensor");
        rt.stopSimulation();
    }
    rt.shutdown();   // lets go of the project's files: Windows deletes no open file
    if (!g_failures) fs::remove_all(root);
    std::printf("editor_nav_test: %s\n", g_failures ? "FAIL" : "PASS");
    return g_failures ? 1 : 0;
}
