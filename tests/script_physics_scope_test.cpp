// script_physics_scope_test — scripts against physics and the hierarchy
// (BUG-0167, BUG-0168).
//
// 1. eng.raycast refuses a length that is not finite, as it refuses such an
//    origin or direction (BUG-0128): an infinite or NaN one reached Jolt and
//    missed without a word.
// 2. A script's cycle check sees a parent set between two script scopes of one
//    tick (BUG-0124).
//
// ScriptHost keeps the parents scripts queue while the world is deferred, so a
// cycle check sees them before flecs does. The queue was cleared only at the
// start of a tick: once applied it went stale, and a parent set outside the
// scripts afterwards (a kit's engSetEntityParent, here a plugin) was not in it.
// A script in a later scope of the same tick (onCollisionEnter, after physics)
// was checked against the stale parent, so setting C's parent to A closed a loop and
// flecs aborted ("possible cycle detected in ChildOf/Parent hierarchy").
#include "capi/eng_internal.h"
#include "components/name.h"
#include "components/rigid_body.h"
#include "components/script_component.h"
#include "components/transform_hierarchy.h"
#include "core/transform.h"
#include "plugins/jolt_plugin.h"
#include "plugins/lua_script_plugin.h"
#include "runtime/platform/headless_platform.h"
#include "runtime/runtime.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>

namespace fs = std::filesystem;
static int g_failures = 0;
#define CHECK(c, ...) do { const bool ok_ = (c); std::printf(ok_ ? "  ok    " : "  FAIL  "); std::printf(__VA_ARGS__); \
                           std::printf("\n"); if (!ok_) ++g_failures; } while (0)

static flecs::entity byName(flecs::world& w, const char* n) {
    flecs::entity f;
    w.each([&](flecs::entity e, const Name& nm) { if (nm.value == n) f = e; });
    return f;
}

// Parents outside the scripts, between their onUpdate and their collisions, as
// a kit's engSetEntityParent does (safeReparent, no queue).
struct Reparenter final : IEnginePlugin {
    const char* name() const override { return "Reparenter"; }
    const char* version() const override { return "1"; }
    void onAttach(RuntimeContext&) override {}
    void onDetach() override {}
    void onSimulationStart(flecs::world&) override {}
    void onSimulationStop() override {}
    void onUpdate(flecs::world& w, float) override {
        flecs::entity a = byName(w, "A"), c = byName(w, "C");
        if (a && c) safeReparent(a, c);
    }
};

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("script_physics_scope_test\n");
    const fs::path root = fs::temp_directory_path() /
        ("script_physics_scope_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root / "assets/scripts");
    std::ofstream(root / "project.json") << "{\"name\":\"t\"}";
    std::ofstream(root / "assets/scripts/body.lua") <<
        "local M = {}\n"
        "function M:onStart()\n"
        "  local function ray(d) return eng.raycast{origin = {x=3,y=5,z=3}, direction = {y=-1}, max_distance = d} end\n"
        "  local function refused(d) local ok, r = pcall(ray, d); return not ok or r == nil end\n"
        "  if refused(1/0) then eng.createEntity('RayInfRefused') end\n"
        "  if refused(0/0) then eng.createEntity('RayNanRefused') end\n"
        "  local r = ray(10)\n"
        "  if r and r.hit and math.abs(r.distance - 5) < 0.01 then eng.createEntity('RayHits') end\n"
        "end\n"
        "function M:onUpdate() eng.setEntityParent(eng.findEntity('A'), eng.findEntity('B')) end\n"
        "function M:onCollisionEnter(other)\n"
        "  eng.setEntityParent(eng.findEntity('C'), eng.findEntity('A'))\n"
        "  eng.createEntity('Tried')\n"
        "end\n"
        "return M\n";

    EngineConfig cfg;
    cfg.openAssetDatabase = false; cfg.autoDetectProject = false; cfg.defaultScene = false;
    cfg.projectRoot = root;
    {
        EngineRuntime engine;
        if (!engine.init(cfg, std::make_unique<HeadlessPlatform>())) { std::printf("FAIL no runtime\n"); return 1; }
        engine.plugins().add(std::make_shared<JoltPlugin>());
        engine.plugins().add(std::make_shared<LuaScriptPlugin>());
        engine.plugins().add(std::make_shared<Reparenter>());   // after the scripts' onUpdate
        engInternalHostLua(&engine);   // `eng` in its scripts
        engine.attachPlugins();
        flecs::world& w = engine.ctx().ecs;
        RigidBody floor{}; floor.bodyType = PhysicsBodyType::Static; floor.halfExtent = {10, 0.5f, 10};
        w.entity().set<Name>({"Floor"}).set<Transform>({{0, -0.5f, 0}, {0, 0, 0, 1}, {1, 1, 1}}).set<RigidBody>(floor);
        w.entity().set<Name>({"Body"}).set<Transform>({{0, 1.0f, 0}, {0, 0, 0, 1}, {1, 1, 1}}).set<RigidBody>(RigidBody{})
            .set<ScriptComponent>({"assets/scripts/body.lua"});
        for (const char* n : {"A", "B", "C"}) w.entity().set<Name>({n}).set<Transform>({});

        engine.startSimulation(EngineRuntime::SimMode::Snapshot);
        bool tried = false, cycle = false;
        for (int i = 0; i < 120 && !tried; ++i) {
            float wall = 0;
            engine.frameBegin(wall);
            engine.tick(1.0f / 60.0f);
            engine.frameEnd();
            flecs::world& sw = engine.simWorld();
            tried = byName(sw, "Tried").is_valid();
            flecs::entity a = byName(sw, "A"), c = byName(sw, "C");
            cycle = a.target(flecs::ChildOf) == c && c.target(flecs::ChildOf) == a;
        }
        flecs::world& rw = engine.simWorld();
        CHECK(byName(rw, "RayHits").is_valid(), "a ray down from 5 m hits the floor 5 m away");
        CHECK(byName(rw, "RayInfRefused").is_valid() && byName(rw, "RayNanRefused").is_valid(),
              "a ray of infinite or NaN length is refused, not a silent miss");
        CHECK(tried, "the box lands, and its script tries to parent C to A after physics");
        flecs::world& sw = engine.simWorld();
        flecs::entity a = byName(sw, "A"), c = byName(sw, "C");
        CHECK(!cycle && a.target(flecs::ChildOf) == c && c.target(flecs::ChildOf) != a,
              "A, which a plugin put under C this tick, stays there, and C is not put under A");
        engine.stopSimulation();
        engine.shutdown();
    }
    std::error_code ec;
    fs::remove_all(root, ec);
    std::printf(g_failures ? "FAILED (%d)\n" : "PASSED\n", g_failures);
    return g_failures != 0;
}
