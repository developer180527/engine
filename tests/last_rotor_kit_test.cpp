// last_rotor_kit_test — The Last Rotor in the editor's Play (WO-126 step 1).
//
// The game's module, built as a shared library (last_rotor_kit, from the same
// sources as sample_last_rotor), is named in a project's "kits" and run the
// way the editor runs it: Play in a snapshot of the edited world, Stop, Play
// again.
//   - an empty scene: the module builds the town square, bakes the navigation
//     mesh, and spawns the player and the seven zombies;
//   - Play again: one player and seven zombies, not two of each;
//   - an authored area (a floor, a PlayerSpawn, a ZombieSpawn of two, placed
//     in the edited world): no town, the player where the marker is, and the
//     a zombie that sees him closes in along the floor.
#include "capi/eng_internal.h"
#include "plugins/stock_plugins.h"
#include "runtime/platform/headless_platform.h"
#include "runtime/runtime.h"

#include "game.h"   // the game's components, as the kit describes them

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;
namespace { int g_failures = 0; }
#define CHECK(cond, ...) do {                                       \
    if (!(cond)) { std::printf("  FAIL  " __VA_ARGS__);            \
                   std::printf("  (%s:%d: %s)\n", __FILE__, __LINE__, engGetLastErrorMessage()); \
                   ++g_failures; }                                  \
    else { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); } \
} while (0)

namespace {

fs::path makeProject() {
    const fs::path root = fs::temp_directory_path() / "engine_last_rotor_kit_test";
    fs::remove_all(root);
    fs::create_directories(root / "assets");
    std::ofstream f(root / "project.json");
    f << "{\"name\":\"last_rotor\",\"assetRoot\":\"assets\",\"kits\":["
      << "{\"name\":\"last_rotor\",\"module\":\"" << LAST_ROTOR_KIT << "\"}]}";
    return root;
}

bool boot(EngineRuntime& rt, const fs::path& root) {
    EngineConfig cfg;
    cfg.projectRoot = root;
    cfg.defaultScene = false;
    cfg.openAssetDatabase = false;
    if (!rt.init(cfg, std::make_unique<HeadlessPlatform>())) return false;
    if (!addProviders(rt)) return false;   // physics, as the editor adds it: the game casts rays and walks capsules
    rt.attachPlugins();
    return rt.hasProject();
}

void steps(EngineRuntime& rt, uint64_t n) {
    const uint64_t until = rt.simulationTicks() + n;
    for (int guard = 0; rt.simulationTicks() < until && guard < 100000; ++guard) rt.tickNoRender(1.0f / 60.0f);
}

struct Zombies { uint32_t count = 0, chasing = 0; };
Zombies zombiesIn(eng::World w) {
    Zombies out;
    eng::Result<eng::Component<rotor::Zombie>> zc = w.component<rotor::Zombie>();
    if (!zc) return out;
    eng::Query<eng::Read<rotor::Zombie>> q(w, *zc);
    q.each([&](auto& b) {
        auto z = b.template column<0>();
        for (uint32_t i = 0; i < b.count(); ++i) {
            ++out.count;
            if (z[i].chasing) ++out.chasing;
        }
    });
    return out;
}

uint32_t named(EngWorld* w, const char* name) {
    // engFindEntity finds one; a second "Player" would be a second run's.
    const EngComponent t = engFindComponent(w, "core.Transform");
    uint32_t n = 0;
    EngQueryDesc d = ENG_INIT(EngQueryDesc);
    const EngQueryTerm term = ENG_TERM(t, ENG_ACCESS_READ, EngTransform);
    d.terms = &term;
    d.term_count = 1;
    EngQuery q = 0;
    if (engCreateQuery(w, &d, &q) != ENG_OK) return 0;
    EngQueryIter* it = nullptr;
    if (engQueryBegin(w, q, &it) == ENG_OK) {
        EngQueryBatch b = ENG_INIT(EngQueryBatch);
        while (engQueryNext(it, &b))
            for (uint32_t i = 0; i < b.count; ++i) {
                char buf[64] = "";
                uint32_t len = 0;
                if (engGetEntityName(w, b.entities[i], buf, sizeof buf, &len) == ENG_OK && std::string(buf) == name) ++n;
            }
        engQueryEnd(it);
    }
    engDestroyQuery(w, q);
    return n;
}

EngVec3 positionOf(EngWorld* w, EngEntity e) {
    EngTransform t{};
    engGetComponent(w, e, engFindComponent(w, "core.Transform"), &t, sizeof t);
    return t.position;
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("last_rotor_kit_test: The Last Rotor as a project's kit, played as the editor plays\n");
    const fs::path root = makeProject();
    EngineRuntime rt;
    CHECK(boot(rt, root), "the project opens");
    engInternalHostCModules(&rt);

    std::printf("\n-- Play an empty scene: the town square --\n");
    CHECK(rt.startSimulation(EngineRuntime::SimMode::Snapshot), "Play, in a snapshot as the editor does");
    CHECK(rt.kits().isLoaded("last_rotor"), "the kit loads from the manifest");
    EngWorld* w = engInternalAcquireKitWorld(&rt, rt.simWorld());
    CHECK(engFindEntity(w, "Ground") && named(w, "House") == 8, "the town square is built (%u houses)", named(w, "House"));
    CHECK(named(w, "Player") == 1 && engNavReady(w) == ENG_TRUE, "a player, and a navigation mesh");
    Zombies z = zombiesIn(eng::World(w));
    CHECK(z.count == 7, "seven zombies (%u)", z.count);
    // A second of play. The player stands at the west end, past every
    // zombie's 18 m sight, so none chases yet: the area below proves the chase.
    steps(rt, 60);
    CHECK(named(w, "Player") == 1 && zombiesIn(eng::World(w)).count == 7, "a second of play, and all still there");
    engInternalReleaseKitWorld(w);
    rt.stopSimulation();

    std::printf("\n-- Stop, and Play again --\n");
    CHECK(rt.startSimulation(EngineRuntime::SimMode::Snapshot), "Play again");
    w = engInternalAcquireKitWorld(&rt, rt.simWorld());
    CHECK(named(w, "Player") == 1 && named(w, "House") == 8 && zombiesIn(eng::World(w)).count == 7,
          "one player, one town, seven zombies: nothing of the first run is left (%u, %u, %u)", named(w, "Player"),
          named(w, "House"), zombiesIn(eng::World(w)).count);
    engInternalReleaseKitWorld(w);
    rt.stopSimulation();

    std::printf("\n-- an authored area: a floor and its markers, placed in the edited world --\n");
    {
        EngWorld* edit = engInternalAcquireKitWorld(&rt, rt.simWorld());
        eng::World ew(edit);
        CHECK(named(edit, "Player") == 0, "the edited world holds no player: Play ran in snapshots");
        uint32_t cube = 0;
        engGetPrimitiveMesh(edit, ENG_PRIMITIVE_CUBE, &cube);
        const EngComponent transform = engFindComponent(edit, "core.Transform");
        const EngComponent rbc = engFindComponent(edit, "core.RigidBody");
        EngEntity floor = 0;
        engCreateEntity(edit, "Floor", &floor);
        const EngTransform ft = {{0, -0.5f, 0}, {0, 0, 0, 1}, {12, 0.5f, 12}};
        engAddComponent(edit, floor, transform, &ft, sizeof ft);
        const EngMeshRenderer mr{cube, 0};
        engAddComponent(edit, floor, engFindComponent(edit, "core.MeshRenderer"), &mr, sizeof mr);
        engAddComponent(edit, floor, rbc, nullptr, 0);
        EngRigidBody rb{};
        engGetComponent(edit, floor, rbc, &rb, sizeof rb);
        rb.body_type = ENG_BODY_STATIC;
        engSetComponent(edit, floor, rbc, &rb, sizeof rb);

        eng::Result<eng::Component<rotor::PlayerSpawn>> ps = ew.component<rotor::PlayerSpawn>();
        eng::Result<eng::Component<rotor::ZombieSpawn>> zs = ew.component<rotor::ZombieSpawn>();
        CHECK(ps && zs, "the game's markers, described as the kit describes them");
        if (ps && zs) {
            eng::Result<eng::Entity> start = ew.createEntity("Start");
            start->add(eng::Component<EngTransform>{transform}, EngTransform{{2, 0.1f, 3}, {0, 0, 0, 1}, {1, 1, 1}});
            start->add(*ps, rotor::PlayerSpawn{-90});
            eng::Result<eng::Entity> pit = ew.createEntity("Pit");
            pit->add(eng::Component<EngTransform>{transform}, EngTransform{{8, 0, 3}, {0, 0, 0, 1}, {1, 1, 1}});
            pit->add(*zs, rotor::ZombieSpawn{2});
        }
        engInternalReleaseKitWorld(edit);
    }
    CHECK(rt.startSimulation(EngineRuntime::SimMode::Snapshot), "Play the area");
    w = engInternalAcquireKitWorld(&rt, rt.simWorld());
    const EngEntity player = engFindEntity(w, "Player");
    const EngVec3 at = positionOf(w, player);
    CHECK(!engFindEntity(w, "Ground") && named(w, "House") == 0, "no town square: the area has its own spawn");
    CHECK(player && std::fabs(at.x - 2) < 0.01f && std::fabs(at.z - 3) < 0.01f,
          "the player stands on the PlayerSpawn (%g, %g)", at.x, at.z);
    CHECK(zombiesIn(eng::World(w)).count == 2 && engNavReady(w) == ENG_TRUE,
          "two zombies from one ZombieSpawn, and a mesh baked from the floor");
    steps(rt, 240);   // four seconds: six metres at a zombie's 2.2 m/s
    const EngVec3 p = positionOf(w, engFindEntity(w, "Player"));
    const EngVec3 zp = positionOf(w, engFindEntity(w, "Zombie"));
    const float d = std::sqrt((zp.x - p.x) * (zp.x - p.x) + (zp.z - p.z) * (zp.z - p.z));
    // The second stands behind the first, which hides the player from it.
    CHECK(zombiesIn(eng::World(w)).chasing >= 1 && d < 2.0f, "the game's systems run: a zombie saw him, and is on him (%g m)", d);
    engInternalReleaseKitWorld(w);
    rt.stopSimulation();
    rt.shutdown();

    if (g_failures) {
        std::printf("\nlast_rotor_kit_test: %d FAILURE(S)\n", g_failures);
        return 1;
    }
    std::printf("\nlast_rotor_kit_test: all passed\n");
    return 0;
}
