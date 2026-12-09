// ── collision_events_test — contacts reach scripts, with no churn ─────────────
//
// WO-048 kept CollisionEvents on a body once it had touched something, so a
// tick makes no structural change. WO-052 made it plain data: counts into the
// world's ContactStream, which holds every contact twice (once from each
// side), sorted by self.
//
// 1. Jolt and Lua. A box falls onto a floor. Its script launches it upward on
//    its first onCollisionEnter, so delivery shows up as motion C++ can see;
//    it then falls and lands again, a few times, as a box does.
//      - the first contact tick names exactly the floor, once
//      - the script received it: the box goes up
//      - no tick lists the floor twice, and enters and exits alternate
//      - quiet ticks have zero counts and an empty stream, and the component
//        stays: the box's flecs table never changes after its first contact
//      - each tick's stream: both sides of every contact, sorted by self, a
//        body's records contiguous; a begin carries a unit normal from self
//        to other, an approach speed and the point where they touch
// 2. The order across substeps, with a scripted provider. In one simulation
//    step of two physics substeps, a pair begins in the first and ends in the
//    second: the stream says began, then ended. (The engine's old sort, by
//    pair with ends first, said the reverse. One substep per simulation step
//    is all the runtime makes today, so only a provider driven like this can
//    show it.)
#include <cstdio>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <vector>

#include <flecs.h>

#include "capi/eng_internal.h"
#include "components/collision_events.h"
#include "components/name.h"
#include "components/rigid_body.h"
#include "components/script_component.h"
#include "core/transform.h"
#include "components/contact_stream.h"
#include "plugins/jolt_plugin.h"
#include "plugins/lua_script_plugin.h"
#include "runtime/platform/headless_platform.h"
#include "runtime/runtime.h"

namespace fs = std::filesystem;
static int g_failures = 0;
#define CHECK(c, ...) do { if(!(c)){std::printf("  FAIL  " __VA_ARGS__);std::printf("\n");++g_failures;} \
                           else {std::printf("  ok    " __VA_ARGS__);std::printf("\n");} } while(0)

// The stream's shape, whatever produced it: both sides of every contact,
// sorted by self, each body's CollisionEvents naming exactly its run.
struct Shape { int unsorted = 0, unpaired = 0, badView = 0; };
static void checkShape(flecs::world& w, Shape& sh) {
    const ContactStream* s = w.try_get<ContactStream>();
    if (!s) { ++sh.badView; return; }
    const std::vector<EngContact>& r = s->records;
    for (size_t i = 1; i < r.size(); ++i) sh.unsorted += r[i - 1].self > r[i].self;
    for (const EngContact& a : r) {
        int mirrors = 0;
        for (const EngContact& b : r)
            mirrors += b.self == a.other && b.other == a.self && b.kind == a.kind &&
                       b.normal.x == -a.normal.x && b.normal.y == -a.normal.y && b.normal.z == -a.normal.z;
        sh.unpaired += mirrors == 0;
    }
    for (size_t i = 0; i < r.size();) {
        size_t j = i;
        uint32_t in = 0, out = 0;
        for (; j < r.size() && r[j].self == r[i].self; ++j) (r[j].kind == ENG_CONTACT_BEGAN ? in : out) += 1;
        const CollisionEvents* ce = w.entity(r[i].self).try_get<CollisionEvents>();
        sh.badView += !ce || ce->tick != s->tick || ce->first != i || ce->entered != in || ce->exited != out;
        i = j;
    }
}

static void joltAndLua() {
    std::printf("1. a box on a floor, through Jolt and a Lua script\n");
    const fs::path root = fs::temp_directory_path() / "engine_collision_events";
    fs::remove_all(root);
    fs::create_directories(root / "scripts");
    fs::create_directories(root / "assets");
    std::ofstream(root / "project.json") << "{}\n";   // the runtime makes no project (WO-107)
    { std::ofstream(root / "scripts" / "bounce.lua") <<
        "local M = {}\n"
        "function M:onStart() self.enters = 0 end\n"
        "function M:onCollisionEnter(other)\n"
        "  self.enters = self.enters + 1\n"
        "  if self.enters == 1 then eng.setVelocity(self.entity, {x = 0, y = 8, z = 0}) end\n"
        "end\n"
        "return M\n"; }

    EngineConfig cfg;
    cfg.openAssetDatabase = false; cfg.autoDetectProject = false; cfg.defaultScene = false;
    cfg.projectRoot = root;
    EngineRuntime engine;
    CHECK(engine.init(cfg, std::make_unique<HeadlessPlatform>()), "a headless runtime");
    engine.plugins().add(std::make_shared<JoltPlugin>());
    engine.plugins().add(std::make_shared<LuaScriptPlugin>());
    engInternalHostLua(&engine);   // `eng` in its scripts
    engine.attachPlugins();
    flecs::world& w = engine.simWorld();

    RigidBody floor{}; floor.bodyType = PhysicsBodyType::Static; floor.halfExtent = {10, 0.5f, 10};
    const flecs::entity f = w.entity().set<Transform>({{0, -0.5f, 0}, {0, 0, 0, 1}, {1, 1, 1}}).set<RigidBody>(floor);
    RigidBody box{}; box.bodyType = PhysicsBodyType::Dynamic; box.halfExtent = {0.5f, 0.5f, 0.5f}; box.mass = 1;
    const flecs::entity b = w.entity().set<Transform>({{0, 1.0f, 0}, {0, 0, 0, 1}, {1, 1, 1}}).set<RigidBody>(box)
                                      .set<Name>({"box"}).set<ScriptComponent>({"scripts/bounce.lua"});
    engine.startSimulation(EngineRuntime::SimMode::InPlace);

    int firstContactEntered = -1, eventTicks = 0, tableChanges = -1, duplicates = 0, outOfTurn = 0, enters = 0, exits = 0;
    int quietNotEmpty = 0, badBegins = 0, begins = 0;
    bool onFloor = false, contacted = false;
    const ecs_table_t* table = nullptr;
    float peakAfterContact = -1e9f;
    Shape shape;
    const int kTicks = 240;
    for (int t = 0; t < kTicks; ++t) {
        engine.tick(1.0f / 60.0f);
        checkShape(w, shape);
        if (const CollisionEvents* ce = b.try_get<CollisionEvents>()) {
            int in = 0, out = 0, others = 0;
            // In the stream's order, as scripts see it: within one tick a
            // contact can end and begin again, and the state follows it.
            forEachContact(w, b.id(), [&](const EngContact& c) {
                if (c.other != f.id()) { ++others; return; }
                if (c.kind == ENG_CONTACT_BEGAN) {
                    ++in; outOfTurn += onFloor; onFloor = true; ++enters;
                    ++begins;
                    const float len = std::sqrt(c.normal.x * c.normal.x + c.normal.y * c.normal.y + c.normal.z * c.normal.z);
                    // From the box towards the floor: down. Where they touch:
                    // the floor's top, y 0. Approaching: a positive speed.
                    badBegins += !(std::fabs(len - 1.0f) < 1e-3f && c.normal.y < -0.9f && std::fabs(c.point.y) < 0.05f &&
                                   c.speed > 0.0f);
                } else {
                    ++out; outOfTurn += !onFloor; onFloor = false; ++exits;
                    badBegins += c.speed != 0.0f || c.normal.y != 0.0f;   // an end carries nothing
                }
            });
            if (!contacted) firstContactEntered = (ce->entered == 1 && ce->exited == 0 && in == 1 && others == 0) ? 1 : 0;
            duplicates += (in > 1) + (out > 1);
            const bool quiet = ce->count() == 0;
            eventTicks += !quiet;
            if (quiet) quietNotEmpty += !w.get<ContactStream>().records.empty() || in || out;
            const ecs_table_t* now = ecs_get_table(w.c_ptr(), b.id());
            if (now != table) { ++tableChanges; table = now; }
            contacted = true;
        } else if (contacted) {
            ++tableChanges;   // the component went away after the first contact: churn
            table = nullptr;
        }
        if (contacted) peakAfterContact = std::max(peakAfterContact, b.get<Transform>().position.y);
    }
    engine.stopSimulation();
    engine.shutdown();
    fs::remove_all(root);

    CHECK(firstContactEntered == 1, "the first contact tick names exactly the floor, once, as a begin");
    CHECK(peakAfterContact > 1.5f, "the script received onCollisionEnter and launched the box (peak y %.2f)", peakAfterContact);
    CHECK(exits >= 1 && enters >= 2, "it left the floor and landed again (%d enters, %d exits)", enters, exits);
    CHECK(duplicates == 0 && outOfTurn == 0, "no tick lists the floor twice, and enters and exits alternate "
          "(%d duplicated, %d out of turn)", duplicates, outOfTurn);
    CHECK(eventTicks < kTicks / 4, "most ticks are quiet: events on %d of %d ticks", eventTicks, kTicks);
    CHECK(quietNotEmpty == 0, "a quiet tick has zero counts and an empty stream (%d were not)", quietNotEmpty);
    CHECK(tableChanges == 0, "after its first contact the box never changes archetype (%d moves): quiet ticks are "
          "zero counts, not a removed component", tableChanges);
    CHECK(shape.unsorted == 0 && shape.unpaired == 0 && shape.badView == 0,
          "every tick's stream: sorted by self, both sides of each contact, each view its exact run "
          "(%d unsorted, %d unpaired, %d bad views)", shape.unsorted, shape.unpaired, shape.badView);
    CHECK(begins >= 2 && badBegins == 0, "%d begins each carry a unit normal towards the floor, the point at its top and "
          "a speed; ends carry none (%d wrong)", begins, badBegins);
}

// ── 2. A scripted provider: the null provider, with contacts we choose ─────
// Substep k of the run returns g_script[k]'s rows. Everything else is the
// null provider's, which keeps bodies and never moves them.
namespace scripted {
EnginePhysicsProviderV1 table;
uint32_t substep = 0;                         // substeps taken this Play
std::vector<std::vector<EnginePhysicsContact>> script;
std::vector<EnginePhysicsContact> pending;    // made by the last substep, not yet read

EnginePhysicsResult step(void* self, float dt) {
    const EnginePhysicsResult r = enginePhysicsNullProvider()->step(self, dt);
    if (substep < script.size()) pending.insert(pending.end(), script[substep].begin(), script[substep].end());
    ++substep;
    return r;
}
uint32_t readContacts(void*, EnginePhysicsContact* out, uint32_t max, uint32_t stride) {
    uint32_t n = 0;
    while (n < max && n < pending.size()) {
        std::memcpy(reinterpret_cast<uint8_t*>(out) + (size_t)n * stride, &pending[n], sizeof pending[n]);
        ++n;
    }
    pending.erase(pending.begin(), pending.begin() + n);
    return n;
}
EnginePhysicsContact row(uint64_t a, uint64_t b, bool began) {
    EnginePhysicsContact c{};
    c.userA = a; c.userB = b; c.began = began ? 1u : 0u;
    if (began) { c.normal[1] = -1.0f; c.speed = 1.0f; }
    return c;
}
}  // namespace scripted

// Two physics substeps in every simulation step: what a provider run at a
// finer step than the simulation's would do.
class TwoSubsteps final : public PhysicsPlugin {
public:
    TwoSubsteps() : PhysicsPlugin(&scripted::table, "test") {}
    void onPhysicsStep(flecs::world& w, float dt) override { PhysicsPlugin::onPhysicsStep(w, dt * 2.0f); }
};

static void orderAcrossSubsteps() {
    std::printf("2. the order across substeps, from a scripted provider\n");
    scripted::table = *enginePhysicsNullProvider();
    scripted::table.step = scripted::step;
    scripted::table.readContacts = scripted::readContacts;

    EngineConfig cfg;
    cfg.openAssetDatabase = false; cfg.autoDetectProject = false; cfg.defaultScene = false;
    EngineRuntime engine;
    CHECK(engine.init(cfg, std::make_unique<HeadlessPlatform>()), "a headless runtime");
    engine.plugins().add(std::make_shared<TwoSubsteps>());
    engInternalHostLua(&engine);   // `eng` in its scripts
    engine.attachPlugins();
    flecs::world& w = engine.simWorld();
    RigidBody rb{}; rb.bodyType = PhysicsBodyType::Dynamic;
    const flecs::entity a = w.entity().set<Transform>({{0, 0, 0}, {0, 0, 0, 1}, {1, 1, 1}}).set<RigidBody>(rb);
    const flecs::entity b = w.entity().set<Transform>({{2, 0, 0}, {0, 0, 0, 1}, {1, 1, 1}}).set<RigidBody>(rb);
    const flecs::entity c = w.entity().set<Transform>({{4, 0, 0}, {0, 0, 0, 1}, {1, 1, 1}}).set<RigidBody>(rb);

    // Simulation step 1 = substeps 0 and 1. a-b begins in 0 and ends in 1;
    // b-c begins in 1. Given in the reverse of the expected order.
    scripted::substep = 0;
    scripted::pending.clear();
    scripted::script = {
        {scripted::row(b.id(), a.id(), true)},
        {scripted::row(c.id(), b.id(), true), scripted::row(a.id(), b.id(), false)},
    };
    engine.startSimulation(EngineRuntime::SimMode::InPlace);
    engine.tick(1.0f / 60.0f);

    std::vector<EngContact> ofA, ofB;
    forEachContact(w, a.id(), [&](const EngContact& r) { ofA.push_back(r); });
    forEachContact(w, b.id(), [&](const EngContact& r) { ofB.push_back(r); });
    CHECK(scripted::substep == 2, "one simulation step ran two substeps (%u)", scripted::substep);
    CHECK(ofA.size() == 2 && ofA[0].kind == ENG_CONTACT_BEGAN && ofA[1].kind == ENG_CONTACT_ENDED &&
          ofA[0].other == b.id() && ofA[1].other == b.id(),
          "a: began with b, then ended with b, in the substeps' order");
    CHECK(ofB.size() == 3 && ofB[0].other == a.id() && ofB[0].kind == ENG_CONTACT_BEGAN &&
          ofB[1].other == a.id() && ofB[1].kind == ENG_CONTACT_ENDED && ofB[2].other == c.id() &&
          ofB[2].kind == ENG_CONTACT_BEGAN,
          "b: by substep, then by other: began a, ended a (substep 1, a < c), began c");
    CHECK(!ofA.empty() && ofA[0].normal.y == 1.0f && ofB.size() == 3 && ofB[0].normal.y == -1.0f,
          "the normal points from self towards other on each side");
    Shape shape;
    checkShape(w, shape);
    CHECK(shape.unsorted == 0 && shape.unpaired == 0 && shape.badView == 0, "the stream's shape holds");

    // A quiet step: counts zero, stream empty, components kept.
    engine.tick(1.0f / 60.0f);
    const CollisionEvents* ca = a.try_get<CollisionEvents>();
    CHECK(ca && ca->count() == 0 && w.get<ContactStream>().records.empty() && c.has<CollisionEvents>(),
          "the next, quiet step: zero counts, an empty stream, the components kept");

    // Stopped on a step with contacts, then Play again in place: no count
    // carries over before the first contact of the new Play.
    scripted::substep = 0;
    scripted::pending.clear();
    scripted::script = {{scripted::row(a.id(), c.id(), true)}};
    engine.tick(1.0f / 60.0f);   // substeps 4 and 5: past the script, so give one
    scripted::substep = 0;
    engine.tick(1.0f / 60.0f);   // a-c begins in this step's first substep
    const CollisionEvents* before = a.try_get<CollisionEvents>();
    const bool hadCounts = before && before->entered == 1;
    engine.stopSimulation();
    scripted::script.clear();
    engine.startSimulation(EngineRuntime::SimMode::InPlace);
    int carried = 0;
    for (int t = 0; t < 3; ++t) {
        engine.tick(1.0f / 60.0f);
        const CollisionEvents* now = a.try_get<CollisionEvents>();
        carried += now && now->count() != 0;
        forEachContact(w, a.id(), [&](const EngContact&) { ++carried; });
    }
    CHECK(hadCounts && carried == 0, "stopped on a step with contacts, then played again: nothing carried over "
          "(%s at stop, %d carried)", hadCounts ? "counts" : "NO counts", carried);
    engine.stopSimulation();
    engine.shutdown();
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("collision_events_test\n");
    joltAndLua();
    orderAcrossSubsteps();
    std::printf("collision_events_test: %d failure(s)\n", g_failures);
    return g_failures ? 1 : 0;
}
