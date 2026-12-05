// script_torture_host — runs one project with a hostile script in it, headless,
// and says what is left afterwards. scripts/script_torture.py starts one of
// these for each script, because the script may take the process with it.
//
//   script_torture_host <project> [ticks]
//
// Two Play sessions: a script that only breaks the second one is caught.
#include "capi/eng_internal.h"
#include "components/entity_id.h"
#include "components/name.h"
#include "components/rigid_body.h"
#include "components/script_component.h"
#include "core/transform.h"
#include "plugins/jolt_plugin.h"
#include "plugins/lua_script_plugin.h"
#include "runtime/platform/headless_platform.h"
#include "runtime/runtime.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc < 2) { std::fprintf(stderr, "usage: script_torture_host <project> [ticks]\n"); return 2; }
    const std::filesystem::path root = argv[1];
    const int ticks = argc > 2 ? std::atoi(argv[2]) : 120;

    EngineConfig cfg;
    cfg.openAssetDatabase = false; cfg.autoDetectProject = false; cfg.defaultScene = false;
    cfg.projectRoot = root;
    {
        EngineRuntime engine;
        if (!engine.init(cfg, std::make_unique<HeadlessPlatform>())) { std::printf("HOST no runtime\n"); return 2; }
        engine.plugins().add(std::make_shared<JoltPlugin>());
        engine.plugins().add(std::make_shared<LuaScriptPlugin>());
        engInternalHostLua(&engine);   // `eng` in its scripts
        engine.attachPlugins();
        flecs::world& w = engine.ctx().ecs;
        RigidBody floor{}; floor.bodyType = PhysicsBodyType::Static; floor.halfExtent = {10, 0.5f, 10};
        w.entity().set<Name>({"Floor"}).set<Transform>({{0, -0.5f, 0}, {0, 0, 0, 1}, {1, 1, 1}}).set<RigidBody>(floor);
        RigidBody box{};
        auto body = w.entity().set<Name>({"Body"}).set<EntityId>({42})
                     .set<Transform>({{0, 1.0f, 0}, {0, 0, 0, 1}, {1, 1, 1}}).set<RigidBody>(box);
        if (std::filesystem::exists(root / "assets/scripts/body.lua"))
            body.set<ScriptComponent>({"assets/scripts/body.lua"});

        for (int session = 1; session <= 2; ++session) {
            std::printf("HOST play %d\n", session);
            engine.startSimulation(EngineRuntime::SimMode::Snapshot);
            for (int i = 0; i < ticks; ++i) {
                float wall = 0;
                engine.frameBegin(wall);
                engine.tick(1.0f / 60.0f);
                engine.frameEnd();
            }
            int bad = 0, n = 0;
            engine.simWorld().each([&](flecs::entity, const Transform& t) {
                ++n;
                if (!std::isfinite(t.position.x) || !std::isfinite(t.position.y) || !std::isfinite(t.position.z) ||
                    !std::isfinite(t.rotation.x) || !std::isfinite(t.rotation.w) || !std::isfinite(t.scale.x)) ++bad;
            });
            std::printf("HOST entities %d not-finite %d\n", n, bad);
            engine.stopSimulation();
            std::printf("HOST stopped %d\n", session);
        }
        engine.shutdown();
    }
    std::printf("HOST clean exit\n");
    return 0;
}
