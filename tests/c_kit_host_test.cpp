// c_kit_host_test — C modules loaded from a project's manifest (WO-094).
//
// The combat kit (samples/combat_c, built as a shared library against only
// include/eng/) and a counter fixture are named in project.json's "kits" and
// run the way the editor runs a kit at Play:
//   - a host without the C API refuses a C module by name;
//   - with it, each module's on_world_start runs at Play and on_world_stop at
//     Stop, in the simulation's C world, and combat drains damage into Health;
//   - what a module made is gone when it stops, so a module that leaves its
//     system behind still counts once a step after Play again, and after a
//     hot reload.
#include "capi/eng_internal.h"
#include "components/name.h"
#include "core/logger.h"
#include "core/transform.h"
#include "runtime/platform/headless_platform.h"
#include "runtime/runtime.h"
#include "runtime/runtime_context.h"
#include "scene/entity_serializer.h"
#include "scene/unknown_components.h"

#include <flecs.h>
#include <nlohmann/json.hpp>

#include "combat.h"

#include <chrono>
#include <cstring>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

namespace fs = std::filesystem;
namespace { int g_failures = 0; }
// How many log lines since `at` hold `needle`.
static int loggedSince(uint64_t at, const char* needle) {
    int n = 0;
    elog::Entry e{};
    for (uint64_t q = at; q < elog::written(); ++q)
        if (elog::read(q, e) && std::strstr(e.msg, needle)) ++n;
    return n;
}

#define CHECK(cond, ...) do {                                       \
    if (!(cond)) { std::printf("  FAIL  " __VA_ARGS__);            \
                   std::printf("  (%s:%d: %s)\n", __FILE__, __LINE__, engGetLastErrorMessage()); \
                   ++g_failures; }                                  \
    else { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); } \
} while (0)

namespace {

struct Count { uint32_t steps, starts, stops, pad; };

fs::path makeProject(const fs::path& counter) {
    const fs::path root = fs::temp_directory_path() / "engine_c_kit_host_test";
    fs::remove_all(root);
    fs::create_directories(root / "assets");
    std::ofstream f(root / "project.json");
    f << "{\"name\":\"ckits\",\"assetRoot\":\"assets\",\"kits\":["
      << "{\"name\":\"combat\",\"module\":\"" << C_KIT_COMBAT << "\"},"
      << "{\"name\":\"counter\",\"module\":\"" << counter.generic_string() << "\"}]}";
    return root;
}

bool boot(EngineRuntime& rt, const fs::path& root) {
    EngineConfig cfg;
    cfg.projectRoot = root;
    cfg.defaultScene = false;
    cfg.openAssetDatabase = false;
    if (!rt.init(cfg, std::make_unique<HeadlessPlatform>())) return false;
    rt.attachPlugins();
    return rt.hasProject();
}

// Frames until n more simulation steps have run.
void steps(EngineRuntime& rt, uint64_t n) {
    const uint64_t until = rt.simulationTicks() + n;
    for (int guard = 0; rt.simulationTicks() < until && guard < 10000; ++guard) {
        rt.tickNoRender(1.0f / 60.0f);
    }
}

Count countOf(EngWorld* w) {
    Count c{};
    const EngComponent k = engFindComponent(w, "counter.Count");
    const EngEntity e = engFindEntity(w, "counter");
    if (k && e) engGetComponent(w, e, k, &c, sizeof c);
    return c;
}

const KitHost::KitStatus* statusOf(EngineRuntime& rt, const char* name) {
    for (const auto& s : rt.kits().status())
        if (s.name == name) return &s;
    return nullptr;
}

} // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("c_kit_host_test: C modules from a project's manifest (WO-094)\n");
    // The counter is copied, so the test can touch it for a hot reload
    // without rebuilding anything.
    const fs::path counter = fs::temp_directory_path() / ("c_module_counter" + fs::path(C_KIT_COUNTER).extension().string());
    fs::copy_file(C_KIT_COUNTER, counter, fs::copy_options::overwrite_existing);
    const fs::path root = makeProject(counter);

    std::printf("\n-- a host without the C API --\n");
    {
        EngineRuntime rt;
        CHECK(boot(rt, root), "the project opens");
        rt.startSimulation();
        const KitHost::KitStatus* s = statusOf(rt, "counter");
        CHECK(!rt.kits().isLoaded("counter") && s && s->state == KitHost::KitStatus::State::LoadFailed,
              "a C module is refused, and the kit says so");
        rt.stopSimulation();
        rt.shutdown();
    }

    std::printf("\n-- Play --\n");
    EngineRuntime rt;
    CHECK(boot(rt, root), "the project opens");
    engInternalHostCModules(&rt);
    CHECK(rt.startSimulation(), "Play");
    CHECK(rt.kits().isLoaded("combat") && rt.kits().isLoaded("counter"), "both C modules load from the manifest");
    // The test holds the simulation's C world too, to look inside it.
    EngWorld* w = engInternalAcquireKitWorld(&rt, rt.simWorld());
    CHECK(countOf(w).starts == 1, "on_world_start ran once, in the world the test sees");
    steps(rt, 5);
    CHECK(countOf(w).steps == 5, "the module's system ran once a step: %u for 5", countOf(w).steps);

    {
        // A kit's system that throws is blamed on the kit, not on whatever
        // flecs names first (WO-107: "eng.world (first edge) threw").
        static int probe;
        const void* was = engInternalSetOwner(w, &probe);
        engInternalNameOwner(w, &probe, "kit 'probe'");
        EngSystemDesc d{};
        d.struct_size = sizeof d;
        d.phase = ENG_PHASE_UPDATE;
        d.name = "probe.throws";
        d.fn = [](const EngSystemContext*, const EngQueryBatch*) { throw std::runtime_error("the probe's bug"); };
        EngSystem sys = 0;
        CHECK(engCreateSystem(w, &d, &sys) == ENG_OK, "a system made as a kit's");
        engInternalSetOwner(w, was);
        const uint64_t from = elog::written();
        steps(rt, 2);
        bool named = false;
        elog::Entry le;
        for (uint64_t q = from; q < elog::written(); ++q)
            if (elog::read(q, le) && std::strstr(le.msg, "'probe.throws' of kit 'probe' threw")) named = true;
        CHECK(named, "when it throws, the log names the system and its kit");
        engInternalDropOwned(w, &probe);
    }

    const EngComponent health = engFindComponent(w, COMBAT_HEALTH);
    EngEntity target = 0;
    engCreateEntity(w, "target", &target);
    CHECK(health && engAddComponent(w, target, health, nullptr, 0) == ENG_OK, "the combat kit's Health, on an entity");
    combatDealDamage(w, target, 30.0f);
    steps(rt, 1);
    CombatHealth h{};
    engGetComponent(w, target, health, &h, sizeof h);
    CHECK(h.current == 70.0f, "the combat kit, loaded from a file, drained 30 damage: %g", h.current);

    std::printf("\n-- Stop, and Play again --\n");
    rt.stopSimulation();
    CHECK(countOf(w).stops == 1, "on_world_stop ran at Stop, while the world still worked");
    CHECK(rt.startSimulation(), "Play again");
    w = engInternalAcquireKitWorld(&rt, rt.simWorld());   // the same world: the simulation runs in place
    engInternalReleaseKitWorld(w);
    CHECK(countOf(w).starts == 2, "on_world_start again");
    const uint32_t before = countOf(w).steps;
    steps(rt, 4);
    CHECK(countOf(w).steps - before == 4,
          "the system the module left behind was destroyed at Stop: %u a step, not 2",
          (countOf(w).steps - before) / 4);
    combatDealDamage(w, target, 10.0f);
    steps(rt, 1);
    engGetComponent(w, target, health, &h, sizeof h);
    CHECK(h.current == 60.0f, "and combat applies a hit once: %g", h.current);

    std::printf("\n-- a hot reload --\n");
    fs::last_write_time(counter, fs::last_write_time(counter) + std::chrono::seconds(5));
    steps(rt, 60);   // the watcher looks every 250 ms
    const Count r = countOf(w);
    CHECK(r.starts == 3 && r.stops == 2, "the counter reloaded: stopped and started again (%u, %u)", r.starts, r.stops);
    const uint32_t reloaded = countOf(w).steps;
    steps(rt, 4);
    CHECK(countOf(w).steps - reloaded == 4, "and still counts once a step after the reload");
    CHECK(rt.kits().isLoaded("counter"), "and is still loaded");

    std::printf("\n-- unloaded and loaded again mid-play (the Plug-in Manager) --\n");
    CHECK(rt.kitUnload("counter") && !rt.kits().isLoaded("counter"), "unloaded mid-play");
    const Count off = countOf(w);
    steps(rt, 3);
    CHECK(off.stops == 3 && countOf(w).steps == off.steps, "stopped, and its system gone: no step counted while unloaded");
    CHECK(rt.kitLoad("counter") && rt.kits().isLoaded("counter"), "loaded again mid-play");
    const Count on = countOf(w);
    steps(rt, 3);
    CHECK(on.starts == 4 && countOf(w).steps - on.steps == 3, "started in the running world, and counting once a step");
    combatDealDamage(w, target, 10.0f);
    steps(rt, 1);
    engGetComponent(w, target, health, &h, sizeof h);
    CHECK(h.current == 50.0f, "the other C kit ran on throughout: %g", h.current);

    engInternalReleaseKitWorld(w);
    rt.stopSimulation();

    std::printf("\n-- Play as the editor does: a snapshot, a fresh world --\n");
    const flecs::world_t* inPlace = rt.simWorld().c_ptr();
    CHECK(rt.startSimulation(EngineRuntime::SimMode::Snapshot), "Play in Snapshot mode");
    CHECK(rt.simWorld().c_ptr() != inPlace, "the simulation runs in a world of its own");
    EngWorld* snap = engInternalAcquireKitWorld(&rt, rt.simWorld());
    const EngComponent snapHealth = engFindComponent(snap, COMBAT_HEALTH);
    EngEntity dummy = 0;
    engCreateEntity(snap, "dummy", &dummy);
    CHECK(snapHealth && engAddComponent(snap, dummy, snapHealth, nullptr, 0) == ENG_OK,
          "the kits registered their components in it");
    const uint32_t snapBefore = countOf(snap).steps;
    combatDealDamage(snap, dummy, 25.0f);
    steps(rt, 3);
    engGetComponent(snap, dummy, snapHealth, &h, sizeof h);
    CHECK(h.current == 75.0f && countOf(snap).steps - snapBefore == 3,
          "and their systems run there, once a step (%g, %u)", h.current, countOf(snap).steps - snapBefore);
    engInternalReleaseKitWorld(snap);
    rt.stopSimulation();
    CHECK(rt.simWorld().c_ptr() == inPlace, "Stop: back to the edited world");

    std::printf("\n-- a C kit's component in the edited scene, through two snapshot Plays --\n");
    {
        // What a designer does after a first Play: an entity in the edited
        // world, with the kit's component on it. Then Play, Stop, Play: each
        // Play is a world of its own, with ids of its own.
        EngWorld* edit = engInternalAcquireKitWorld(&rt, rt.simWorld());
        const EngComponent editHealth = engFindComponent(edit, COMBAT_HEALTH);
        EngEntity crate = 0;
        engCreateEntity(edit, "crate", &crate);
        const CombatHealth worn{40.0f, 100.0f};
        CHECK(editHealth && engAddComponent(edit, crate, engFindComponent(edit, "core.Transform"), nullptr, 0) == ENG_OK &&
                  engAddComponent(edit, crate, editHealth, &worn, sizeof worn) == ENG_OK,
              "a crate in the edited world, worn to 40");
        engInternalReleaseKitWorld(edit);
        for (int play = 1; play <= 2; ++play) {
            CHECK(rt.startSimulation(EngineRuntime::SimMode::Snapshot), "Play %d in Snapshot mode", play);
            EngWorld* sw = engInternalAcquireKitWorld(&rt, rt.simWorld());
            const EngEntity c = engFindEntity(sw, "crate");
            CombatHealth got{};
            const EngResult r = c ? engGetComponent(sw, c, engFindComponent(sw, COMBAT_HEALTH), &got, sizeof got)
                                  : ENG_ERROR_NOT_FOUND;
            CHECK(c && r == ENG_OK && got.current == 40.0f && got.max == 100.0f,
                  "Play %d: the crate's Health came with the scene (%s, %d, %g)", play, c ? "found" : "no crate",
                  (int)r, got.current);
            engInternalReleaseKitWorld(sw);
            rt.stopSimulation();
        }
        EngWorld* back = engInternalAcquireKitWorld(&rt, rt.simWorld());
        CombatHealth after{};
        CHECK(engGetComponent(back, engFindEntity(back, "crate"), engFindComponent(back, COMBAT_HEALTH), &after,
                              sizeof after) == ENG_OK && after.current == 40.0f,
              "and the edited world's crate is as it was (%g)", after.current);
        engInternalReleaseKitWorld(back);
    }
    rt.shutdown();

    std::printf("\n-- the editor: a scene with a C kit's component, Play twice, Add Component --\n");
    {
        // The editor plays in snapshot worlds only, so a C kit never runs in
        // the edited world. A scene saved with combat.Health on a crate is
        // opened there before any Play.
        EngineRuntime ed;
        CHECK(boot(ed, root), "the project opens in a second host");
        engInternalHostCModules(&ed);
        flecs::world& edit = ed.ctx().ecs;
        const char* crateJson = R"({"id": 7001, "combat.Health": {"current": 40.0, "max": 100.0}})";
        {
            flecs::entity proto = edit.entity().set<Name>({"crate"}).set<Transform>({});
            EntitySerde::SerdeContext sc;
            sc.mode = EntitySerde::SerdeMode::Memory;
            nlohmann::json je = EntitySerde::saveEntity(proto, sc);
            proto.destruct();
            const nlohmann::json extra = nlohmann::json::parse(crateJson);
            je["id"] = extra["id"];
            je["combat.Health"] = extra["combat.Health"];
            EntitySerde::SerdeContext lc;
            lc.mode = EntitySerde::SerdeMode::Memory;
            EntitySerde::createEntity(edit, je, lc, EntitySerde::IdPolicy::Preserve);
            // A component nothing in this process ever registers, on two
            // entities: each load keeps it quietly, and the loader says it
            // once, for the whole world (a scene's load does).
            nlohmann::json odd = je;
            odd.erase("combat.Health");
            odd["mystery.Thing"] = {{"a", 1}};
            const uint64_t at = elog::written();
            flecs::entity m[2];
            for (int i = 0; i < 2; ++i) {
                odd["id"] = 7002 + i;
                m[i] = EntitySerde::createEntity(edit, odd, lc, EntitySerde::IdPolicy::Preserve);
            }
            CHECK(loggedSince(at, "not registered here") == 0, "an entity's load keeps an unknown component quietly");
            EntitySerde::reportKept(edit, "test.scene");
            CHECK(loggedSince(at, "not registered here") == 1 && loggedSince(at, "\"mystery.Thing\" (2 entities)") == 1,
                  "one warning for the world: the key and on how many entities");
            for (flecs::entity e : m) if (e) e.destruct();
        }
        flecs::entity crate;
        edit.each([&](flecs::entity e, const Name& n) { if (n.value == "crate") crate = e; });
        const UnknownComponents* kept = crate ? crate.try_get<UnknownComponents>() : nullptr;
        CHECK(kept && kept->blobs.count(COMBAT_HEALTH), "opened before any Play: the crate's Health is kept as it was");
        CHECK(engInternalKitComponents(edit).empty(), "and the edited world has no C component yet");

        auto healthIn = [](flecs::world& fw, flecs::entity e, CombatHealth& out) {
            for (const EngInternalKitComponent& k : engInternalKitComponents(fw))
                if (std::string(k.name) == COMBAT_HEALTH)
                    if (const void* p = ecs_get_id(fw.c_ptr(), e, k.id)) { std::memcpy(&out, p, sizeof out); return true; }
            return false;
        };
        auto findNamed = [](flecs::world& fw, const char* name) {
            flecs::entity found;
            fw.each([&](flecs::entity e, const Name& n) { if (n.value == name) found = e; });
            return found;
        };

        const uint64_t beforePlay = elog::written();
        CHECK(ed.startSimulation(EngineRuntime::SimMode::Snapshot), "Play 1");
        CHECK(loggedSince(beforePlay, "not registered here") == 0,
              "Play 1 warns of nothing kept: the kit took back what the snapshot kept for it");
        CombatHealth hp{};
        flecs::world& game1 = ed.simWorld();
        CHECK(healthIn(game1, findNamed(game1, "crate"), hp) && hp.current == 40.0f,
              "Play 1: the kept Health became the crate's when the kit registered it (%g)", hp.current);
        ed.stopSimulation();

        // After a Play, the edited world has the kit's components, as a C++
        // kit's onAttach gives it its own: the kept data is the component now.
        bool listed = false, addable = false, inboxAddable = true;
        for (const EngInternalKitComponent& k : engInternalKitComponents(edit)) {
            if (std::string(k.name) == COMBAT_HEALTH) { listed = true; addable = k.flags & ENG_COMPONENT_EDITOR_ADDABLE; }
            if (std::string(k.name) == COMBAT_DAMAGE_INBOX) inboxAddable = k.flags & ENG_COMPONENT_EDITOR_ADDABLE;
        }
        CHECK(listed && addable && !inboxAddable,
              "after Play the edited world lists combat.Health, addable; the inbox is not");
        hp = {};
        CHECK(healthIn(edit, crate, hp) && hp.current == 40.0f && !crate.has<UnknownComponents>(),
              "the crate's Health is a component in the edited world now (%g), nothing kept", hp.current);

        // Add Component, as the inspector does it: defaults.
        flecs::entity barrel = edit.entity().set<Name>({"barrel"}).set<Transform>({});
        uint64_t healthId = 0;
        for (const EngInternalKitComponent& k : engInternalKitComponents(edit))
            if (std::string(k.name) == COMBAT_HEALTH) healthId = k.id;
        CHECK(engInternalAddKitComponent(edit, barrel, healthId), "Add Component: combat.Health on a barrel");
        CHECK(!engInternalAddKitComponent(edit, barrel, healthId), "not twice");
        hp = {};
        CHECK(healthIn(edit, barrel, hp) && hp.current == 100.0f && hp.max == 100.0f,
              "with the kit's defaults (%g / %g)", hp.current, hp.max);

        CHECK(ed.startSimulation(EngineRuntime::SimMode::Snapshot), "Play 2");
        flecs::world& game2 = ed.simWorld();
        CombatHealth c2{}, b2{};
        CHECK(healthIn(game2, findNamed(game2, "crate"), c2) && healthIn(game2, findNamed(game2, "barrel"), b2) &&
                  c2.current == 40.0f && b2.current == 100.0f,
              "Play 2, a world with ids of its own: the crate at 40, the barrel at 100 (%g, %g)", c2.current, b2.current);
        ed.stopSimulation();

        // What a scene save writes of each entity (SceneSerializer).
        int saved = 0;
        EntitySerde::SerdeContext sc;
        sc.mode = EntitySerde::SerdeMode::Disk;
        edit.each([&](flecs::entity e, const Name&, const Transform&) {
            if (EntitySerde::saveEntity(e, sc).contains(COMBAT_HEALTH)) ++saved;
        });
        CHECK(saved == 2, "the edited scene saves both Healths (%d)", saved);
        ed.shutdown();
    }

    std::printf("\n-- two kits whose modules call themselves one name (WO-107) --\n");
    {
        // A second copy of the counter, under another kit name: the module
        // inside it says "counter" too, and names are unique (eng_module.h).
        const fs::path twin = fs::temp_directory_path() / ("c_module_counter_twin" + counter.extension().string());
        fs::copy_file(C_KIT_COUNTER, twin, fs::copy_options::overwrite_existing);
        const fs::path dup = fs::temp_directory_path() / "engine_c_kit_host_dup";
        fs::remove_all(dup);
        fs::create_directories(dup / "assets");
        {
            std::ofstream f(dup / "project.json");
            f << "{\"name\":\"dup\",\"kits\":[{\"name\":\"one\",\"module\":\"" << counter.generic_string()
              << "\"},{\"name\":\"two\",\"module\":\"" << twin.generic_string() << "\"}]}";
        }
        EngineRuntime d;
        CHECK(boot(d, dup), "the project opens");
        engInternalHostCModules(&d);
        d.startSimulation();
        const KitHost::KitStatus* two = statusOf(d, "two");
        CHECK(d.kits().isLoaded("one") && !d.kits().isLoaded("two") && two &&
                  two->state == KitHost::KitStatus::State::LoadFailed &&
                  two->message.find("'one'") != std::string::npos,
              "the second is refused by name, naming the first (%s)", two ? two->message.c_str() : "no status");
        CHECK(d.kits().anyFailed(), "and the start says a kit failed");
        d.stopSimulation();
        d.shutdown();
        {
            std::ofstream f(dup / "project.json");
            f << "{\"name\":\"dup\",\"kits\":[{\"name\":\"one\",\"module\":\"a\"},{\"name\":\"one\",\"module\":\"b\"}]}";
        }
        EngineRuntime same;
        CHECK(!boot(same, dup) && same.bootError().find("kits[1].name") != std::string::npos,
              "two manifest kits of one name refuse the project, naming the key (%s)", same.bootError().c_str());
    }
    std::printf("\n-- a kit's declared components, in the edited world before any Play --\n");
    {
        const fs::path droot = fs::temp_directory_path() / "engine_c_kit_host_declares";
        fs::remove_all(droot);
        fs::create_directories(droot / "assets");
        { std::ofstream(droot / "project.json") << "{\"name\":\"decl\",\"assetRoot\":\"assets\",\"kits\":["
                                                << "{\"name\":\"declares\",\"module\":\"" << C_KIT_DECLARES << "\"}]}"; }
        EngineRuntime ed;
        CHECK(boot(ed, droot), "a project with a kit that declares its component opens");
        engInternalHostCModules(&ed);
        flecs::world& edit = ed.ctx().ecs;
        const EngInternalKitComponent* marker = nullptr;
        std::vector<EngInternalKitComponent> listed = engInternalKitComponents(edit);
        for (const EngInternalKitComponent& k : listed) if (std::string(k.name) == "declares.Marker") marker = &k;
        CHECK(marker && (marker->flags & ENG_COMPONENT_EDITOR_ADDABLE),
              "the kit loaded: declares.Marker is in the edited world, addable, before any Play");
        const uint64_t id = marker ? marker->id : 0;
        flecs::entity box = edit.entity().set<Name>({"box"}).set<Transform>({});
        CHECK(id && engInternalAddKitComponent(edit, box, id), "Add Component works on it at once");
        struct M { float weight; uint32_t kind; } m{};
        const void* p = id ? ecs_get_id(edit.c_ptr(), box, id) : nullptr;
        if (p) std::memcpy(&m, p, sizeof m);
        CHECK(p && m.weight == 2.5f && m.kind == 7, "with the declared defaults (%g, %u)", m.weight, m.kind);
        CHECK(ed.startSimulation(EngineRuntime::SimMode::Snapshot) && ed.kits().isLoaded("declares"),
              "Play: on_world_start found it declared in the simulation's world");
        ed.stopSimulation();
        listed = engInternalKitComponents(edit);
        uint32_t n = 0;
        for (const EngInternalKitComponent& k : listed) if (std::string(k.name) == "declares.Marker") { ++n; CHECK(k.id == id, "after Play: the same component, not a second"); }
        CHECK(n == 1, "listed once");
        ed.shutdown();
    }

    std::printf(g_failures ? "\nFAILED: %d\n" : "\nall passed\n", g_failures);
    return g_failures ? 1 : 0;
}
