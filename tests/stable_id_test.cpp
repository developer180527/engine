// ── stable_id_test — one entity per stable id, and ids a replay mints again ──
// WO-097. A stable id (EntityId) is what commands, save files and references
// name an entity by. Before this order:
//   - flecs' clone() copied it, so a template's copies all held its id, and
//     every command for one went to the template (fps_shooter's zombies never
//     moved);
//   - an id given during the simulation came from std::random_device, so a
//     game that spawned put a different value into a hashed component on
//     each run.
// Here: a copy that takes another's id is renumbered, with a warning naming
// both; the scene loader still renumbers its own way; and two runs that clone
// during the simulation give the same ids and the same world hash.
#include <eng/engine.h>

#include "capi/eng_internal.h"
#include "components/entity_id_util.h"
#include "components/meta_registry.h"
#include "core/logger.h"
#include "runtime/runtime.h"
#include "runtime/sim_classification.h"
#include "runtime/sim_hash.h"
#include "scene/entity_serializer.h"

#include <flecs.h>

#include <cstdio>
#include <cstring>
#include <algorithm>
#include <set>
#include <string>
#include <vector>

namespace { int g_failures = 0; }
#define CHECK(c, ...) do { if (!(c)) { std::printf("  FAIL  " __VA_ARGS__); std::printf("  (line %d)\n", __LINE__); ++g_failures; } \
                           else { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); } } while (0)

namespace {

bool loggedSince(uint64_t at, const char* needle) {
    elog::Entry e{};
    for (uint64_t q = at; q < elog::written(); ++q)
        if (elog::read(q, e) && std::strstr(e.msg, needle)) return true;
    return false;
}

// One run: a program engine whose fixed-step system clones a template three
// times, a step apart. Returns the world's hash, and the clones' stable ids.
struct Run { uint64_t hash = 0; std::vector<uint64_t> ids; std::vector<uint64_t> created; };
struct Spawner { EngEntity tmpl = 0; int left = 3; std::vector<EngEntity> made, created; };

void spawn(const EngSystemContext* c, const EngQueryBatch*) {
    Spawner* s = static_cast<Spawner*>(c->user);
    if (s->left-- <= 0) return;
    EngEntity e = 0;
    if (engCloneEntity(c->world, s->tmpl, "copy", &e) == ENG_OK) s->made.push_back(e);
    // And one made from nothing, as a game spawns its player and its enemies.
    if (engCreateEntity(c->world, "spawned", &e) == ENG_OK) s->created.push_back(e);
}

Run oneRun() {
    Run out;
    EngEngineDesc ed = ENG_INIT(EngEngineDesc);
    ed.api_version = ENG_API_VERSION;
    EngEngine* engine = nullptr;
    EngWorld* w = nullptr;
    if (engCreateEngine(&ed, &engine) != ENG_OK || engCreateWorld(engine, nullptr, &w) != ENG_OK) return out;
    EngEntity tmpl = 0;
    engCreateEntity(w, "template", &tmpl);
    const EngTransform t = {{1, 2, 3}, {0, 0, 0, 1}, {1, 1, 1}};
    engAddComponent(w, tmpl, engFindComponent(w, "core.Transform"), &t, sizeof t);
    uint64_t sid[2] = {0, 0};
    engGetEntityStableId(w, tmpl, sid);   // minted inside the simulation, too
    Spawner s;
    s.tmpl = tmpl;
    EngSystemDesc sd = ENG_INIT(EngSystemDesc);
    sd.phase = ENG_PHASE_FIXED_UPDATE;
    sd.name = "test.spawn";
    sd.fn = spawn;
    sd.user = &s;
    EngSystem sys = 0;
    engCreateSystem(w, &sd, &sys);
    for (int i = 0; i < 6; ++i) {
        EngStepInfo info = ENG_INIT(EngStepInfo);
        engStepWithDelta(engine, 1.0 / 60.0, &info);
    }
    out.ids.push_back(sid[0]);
    for (EngEntity e : s.made) {
        uint64_t id[2] = {0, 0};
        engGetEntityStableId(w, e, id);
        out.ids.push_back(id[0]);
    }
    // Read, not asked for: engGetEntityStableId would mint one itself.
    flecs::world& sim = engInternalRuntime(engine)->simWorld();
    for (EngEntity e : s.created) {
        const EntityId* id = flecs::entity(sim, e).try_get<EntityId>();
        out.created.push_back(id ? id->value : 0);
    }
    out.hash = simhash::hashWorld(sim);
    engDestroySystem(w, sys);
    engDestroyWorld(w);
    engDestroyEngine(engine);
    return out;
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("stable_id_test\n");

    std::printf("-- a copy that takes another's id --\n");
    {
        flecs::world w;
        MetaRegistry::registerAll(w);
        simhash::registerClassification(w);
        flecs::entity a = w.entity().set<Name>({"template"}).set<EntityId>({42});
        const uint64_t at = elog::written();
        flecs::entity b = a.clone();   // what fps_shooter's game did
        const EntityId* bid = b.try_get<EntityId>();
        CHECK(a.get<EntityId>().value == 42 && bid && bid->value != 42 && bid->value != 0,
              "flecs' clone: the copy is renumbered (%llu), the template keeps 42",
              bid ? (unsigned long long)bid->value : 0ull);
        CHECK(loggedSince(at, "which entity") && loggedSince(at, "'template'"), "with a warning naming both");
        CHECK(findById(w, 42) == a && findById(w, bid ? bid->value : 0) == b, "so each id resolves to its own entity");
        CHECK(w.get<StableIdIndex>().renumbered == 1, "one renumbered");

        flecs::entity c = w.entity();
        c.set<EntityId>({bid->value});   // set by hand, as a C++ kit might
        CHECK(c.get<EntityId>().value != bid->value, "an id set by hand to one that is held: renumbered too");
        a.set<EntityId>({42});   // setting an entity's own id again is not a copy
        CHECK(a.get<EntityId>().value == 42 && w.get<StableIdIndex>().renumbered == 2, "an entity keeps its own id when set again");

        a.destruct();
        flecs::entity d = w.entity().set<EntityId>({42});
        CHECK(d.get<EntityId>().value == 42, "once its holder is gone, an id is free again");

        // The scene loader renumbers its own way, before the set.
        EntitySerde::SerdeContext ctx;
        ctx.mode = EntitySerde::SerdeMode::Memory;
        nlohmann::json je = {{"id", 42}};
        flecs::entity loaded = EntitySerde::createEntity(w, je, ctx, EntitySerde::IdPolicy::Preserve);
        CHECK(loaded.get<EntityId>().value != 42 && d.get<EntityId>().value == 42 && w.get<StableIdIndex>().renumbered == 2,
              "a scene entity whose id is taken: the loader gives it another, as before");
    }

    std::printf("-- ids a simulation mints --\n");
    {
        flecs::world a, b;
        a.set<StableIdSequence>({});
        b.set<StableIdSequence>({});
        const uint64_t a1 = mintEntityId(a), a2 = mintEntityId(a), b1 = mintEntityId(b), b2 = mintEntityId(b);
        CHECK(a1 == b1 && a2 == b2 && a1 != a2 && a1 && a2, "two simulations mint the same ids, in order (%llx, %llx)",
              (unsigned long long)a1, (unsigned long long)a2);
        flecs::world c, d;
        CHECK(mintEntityId(c) != mintEntityId(d), "outside a simulation, random");

        const Run r1 = oneRun(), r2 = oneRun();
        CHECK(r1.ids.size() == 4 && r1.ids == r2.ids, "two runs that clone during the simulation: the same stable ids (%zu)",
              r1.ids.size());
        std::set<uint64_t> distinct(r1.ids.begin(), r1.ids.end());
        CHECK(distinct.size() == r1.ids.size() && !distinct.count(0), "each its own");
        CHECK(r1.created.size() == 3 && r1.created == r2.created &&
                  std::find(r1.created.begin(), r1.created.end(), 0ull) == r1.created.end(),
              "an entity created during the simulation has its stable id from birth, the same each run: a command "
              "(a character's move) can name it");
        CHECK(r1.hash && r1.hash == r2.hash, "and the same world hash (%llx, %llx)", (unsigned long long)r1.hash,
              (unsigned long long)r2.hash);
    }

    std::printf(g_failures ? "\nFAILED: %d\n" : "\nall passed\n", g_failures);
    return g_failures ? 1 : 0;
}
