// ── physics_runtime_sync_test — bodies follow the world during Play ──────────
//
// PhysicsPlugin spawns, despawns and drives bodies from what changed since the
// last step (the RigidBody, CharacterController and Transform change streams),
// not from a scan of every body each step (The Last Rotor, 2026-12-07). What a
// scan found by looking again each step is driven here, one change at a time,
// and checked by a ray straight down: it hits the body, or the floor under it.
//
//   1. a body made mid-play is spawned
//   2. its RigidBody removed: the body goes
//   3. its entity deleted: the body goes
//   4. a body inside a hierarchy is refused, and spawned once unparented
//   5. a RigidBody before its Transform: spawned when the Transform comes
//   6. a kinematic body follows its Transform when it is set
#include <cstdio>
#include <memory>

#include <flecs.h>

#include "components/rigid_body.h"
#include "core/transform.h"
#include "plugins/jolt_plugin.h"
#include "runtime/platform/headless_platform.h"
#include "runtime/runtime.h"

static int g_failures = 0;
#define CHECK(c, ...) do { if(!(c)){std::printf("  FAIL  " __VA_ARGS__);std::printf("\n");++g_failures;} \
                           else {std::printf("  ok    " __VA_ARGS__);std::printf("\n");} } while(0)

namespace {

RigidBody staticBox(PhysicsBodyType type = PhysicsBodyType::Static) {
    RigidBody rb{};
    rb.bodyType = type;
    rb.halfExtent = {0.5f, 0.5f, 0.5f};
    rb.mass = 1;
    rb.useGravity = false;
    return rb;
}

Transform at(float x, float y = 0.5f) { return Transform{{x, y, 0}, {0, 0, 0, 1}, {1, 1, 1}}; }

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("physics_runtime_sync_test\n");

    EngineConfig cfg;
    cfg.openAssetDatabase = false; cfg.autoDetectProject = false; cfg.defaultScene = false;
    EngineRuntime engine;
    CHECK(engine.init(cfg, std::make_unique<HeadlessPlatform>()), "a headless runtime");
    auto jolt = std::make_shared<JoltPlugin>();
    engine.plugins().add(jolt);
    engine.attachPlugins();
    flecs::world& w = engine.simWorld();

    RigidBody floorRb{}; floorRb.bodyType = PhysicsBodyType::Static; floorRb.halfExtent = {50, 0.5f, 50};
    const flecs::entity floor = w.entity().set<Transform>({{0, -0.5f, 0}, {0, 0, 0, 1}, {1, 1, 1}}).set<RigidBody>(floorRb);
    engine.startSimulation(EngineRuntime::SimMode::InPlace);
    auto tick = [&](int n = 1) { for (int i = 0; i < n; ++i) engine.tick(1.0f / 60.0f); };
    // What a ray straight down at x meets: an entity id, 0 for nothing.
    auto below = [&](float x) {
        const RaycastHit h = jolt->raycast(x, 50.0f, 0.0f, 0.0f, -1.0f, 0.0f, 100.0f);
        return h.hit ? h.entity : 0ull;
    };
    tick();
    CHECK(below(10) == floor.id(), "the floor is there");

    std::printf("1. made mid-play\n");
    const flecs::entity a = w.entity().set<Transform>(at(10)).set<RigidBody>(staticBox());
    tick();
    CHECK(below(10) == a.id(), "a box made during Play has a body the next step");

    std::printf("2. its RigidBody removed\n");
    const int count = jolt->bodyCount();
    a.remove<RigidBody>();
    tick();
    CHECK(below(10) == floor.id() && jolt->bodyCount() == count - 1,
          "the entity lives on and its body is gone (%d bodies)", jolt->bodyCount());

    std::printf("3. its entity deleted\n");
    const flecs::entity b = w.entity().set<Transform>(at(12)).set<RigidBody>(staticBox());
    tick();
    CHECK(below(12) == b.id(), "a second box");
    b.destruct();
    tick();
    CHECK(below(12) == floor.id(), "deleted: its body is gone");

    std::printf("4. inside a hierarchy\n");
    const flecs::entity parent = w.entity().set<Transform>(at(0, 0));
    const flecs::entity c = w.entity().set<Transform>(at(14)).set<RigidBody>(staticBox()).child_of(parent);
    tick(3);
    CHECK(below(14) == floor.id(), "parented: refused, no body");
    c.remove(flecs::ChildOf, parent);
    tick();
    CHECK(below(14) == c.id(), "unparented: spawned the next step");

    std::printf("5. a RigidBody before its Transform\n");
    const flecs::entity d = w.entity().set<RigidBody>(staticBox());
    tick(3);
    CHECK(below(16) == floor.id(), "no Transform: nothing yet");
    d.set<Transform>(at(16));
    tick();
    CHECK(below(16) == d.id(), "the Transform came: spawned");

    std::printf("6. a kinematic body follows its Transform\n");
    const flecs::entity k = w.entity().set<Transform>(at(20)).set<RigidBody>(staticBox(PhysicsBodyType::Kinematic));
    tick();
    CHECK(below(20) == k.id(), "a kinematic box at x 20");
    k.set<Transform>(at(24));
    tick(3);
    CHECK(below(24) == k.id() && below(20) == floor.id(), "its Transform set to x 24: the body went there");

    engine.stopSimulation();
    if (g_failures) {
        std::printf("\nphysics_runtime_sync_test: %d FAILURE(S)\n", g_failures);
        return 1;
    }
    std::printf("\nphysics_runtime_sync_test: all passed\n");
    return 0;
}
