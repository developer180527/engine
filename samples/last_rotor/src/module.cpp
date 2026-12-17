// ── module.cpp — The Last Rotor as a module: started with each world ────────
//
// The game is an eng::module (eng_module.h, WO-126), so the same sources run
// two ways:
//   linked in    sample_last_rotor lists rotorModule() in its engine's
//                modules (main.cpp), and draws its UI over the Game here;
//   a kit        last_rotor_kit, a shared library named in a project's
//                "kits": the editor starts it at each Play, in the
//                simulation's world, and stops it at Stop (module_entry.cpp).
// At a world's start: the components, the meshes and the looks; the town
// square if the world has no PlayerSpawn (an authored area has one); then the
// navigation mesh, the player, the zombies and the systems.
#include "game.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace rotor {

bool ok(EngResult r, const char* what) {
    if (r == ENG_OK) return true;
    std::fprintf(stderr, "last_rotor: %s failed (%d): %s\n", what, (int)r, engGetLastErrorMessage());
    return false;
}

namespace {

// The Games of the worlds this module started: a program that links it in
// finds its world's here. One per world, so never a world's handles in the
// module's own state (eng_base.h, Worlds).
std::vector<std::pair<EngWorld*, Game*>>& games() {
    static std::vector<std::pair<EngWorld*, Game*>> g;
    return g;
}

template <class T> bool find(eng::World w, eng::Component<T>& out, const char* what) {
    eng::Result<eng::Component<T>> c = w.component<T>();
    if (!ok(c, what)) return false;
    out = *c;
    return true;
}

bool components(Game& g) {
    eng::World w = g.world;
    return find(w, g.transform, "core.Transform") && find(w, g.camera, "core.Camera") &&
           find(w, g.light, "core.Light") && find(w, g.renderer, "core.MeshRenderer") &&
           find(w, g.rigidBody, "core.RigidBody") && find(w, g.controller, "core.CharacterController") &&
           find(w, g.characterState, "core.CharacterState") && find(w, g.zombie, "rotor.Zombie") &&
           find(w, g.playerSpawn, "rotor.PlayerSpawn") && find(w, g.zombieSpawn, "rotor.ZombieSpawn") &&
           find(w, g.exit, "rotor.Exit") && find(w, g.survivor, "rotor.Survivor");
}

// The looks: linear colour, roughness, metallic. The bulb is past 1, so it
// reads as lit in the dark. Made in code (engCreateMaterial), headless too.
bool looks(Game& g) {
    EngWorld* w = g.world.get();
    if (!(ok(engGetPrimitiveMesh(w, ENG_PRIMITIVE_CUBE, &g.mesh.cube), "the cube") &&
          ok(engGetPrimitiveMesh(w, ENG_PRIMITIVE_PLANE, &g.mesh.plane), "the plane") &&
          ok(engGetPrimitiveMesh(w, ENG_PRIMITIVE_SPHERE, &g.mesh.sphere), "the sphere")))
        return false;
    auto look = [&](uint32_t& out, EngVec3 color, float roughness, float metallic, const char* what) {
        const EngMaterialDesc d{sizeof d, color, roughness, metallic};
        return ok(engCreateMaterial(w, &d, &out), what);
    };
    return look(g.look.asphalt, {0.09f, 0.09f, 0.1f}, 0.95f, 0, "asphalt") &&
           look(g.look.brick, {0.32f, 0.13f, 0.09f}, 0.9f, 0, "brick") &&
           look(g.look.plaster, {0.3f, 0.28f, 0.25f}, 0.85f, 0, "plaster") &&
           look(g.look.rust, {0.35f, 0.17f, 0.08f}, 0.6f, 0.7f, "rust") &&
           look(g.look.wood, {0.36f, 0.24f, 0.13f}, 0.8f, 0, "wood") &&
           look(g.look.skin, {0.32f, 0.4f, 0.26f}, 0.7f, 0, "sick skin") &&
           look(g.look.rags, {0.16f, 0.14f, 0.12f}, 0.95f, 0, "rags") &&
           look(g.look.bulb, {4.0f, 3.0f, 1.6f}, 0.3f, 0, "a bulb");
}

void unloadLooks(Game& g) {
    EngWorld* w = g.world.get();
    for (uint32_t m : {g.look.asphalt, g.look.brick, g.look.plaster, g.look.rust, g.look.wood, g.look.skin,
                       g.look.rags, g.look.bulb})
        if (m) engUnloadMaterial(w, m);
    g.look = {};
}

// The spawn markers: the PlayerSpawn (the first, if an area has several) and
// one point per zombie. False with no PlayerSpawn.
bool readSpawns(Game& g) {
    bool found = false;
    eng::Query<eng::Read<EngTransform>, eng::Read<PlayerSpawn>> players(g.world, g.transform, g.playerSpawn);
    players.each([&](auto& b) {
        if (found || b.count() == 0) return;
        g.player.spawn = v3(b.template column<0>()[0].position);
        g.player.spawnYaw = b.template column<1>()[0].yaw_degrees * 3.14159265f / 180.0f;
        found = true;
    });
    // The title's view: a camera the area places (the town square's "Title
    // Camera"), read before the player's own exists. None: the title shows
    // whatever camera is primary.
    if (!g.titleCamera) {
        eng::Query<eng::Read<EngCamera>> cameras(g.world, g.camera);
        cameras.each([&](auto& b) {
            for (EngEntity e : b.entities())
                if (!g.titleCamera && e != g.player.camera) g.titleCamera = e;
        });
    }
    g.zombieSpawns.clear();
    eng::Query<eng::Read<EngTransform>, eng::Read<ZombieSpawn>> zombies(g.world, g.transform, g.zombieSpawn);
    zombies.each([&](auto& b) {
        auto at = b.template column<0>();
        auto zs = b.template column<1>();
        for (uint32_t i = 0; i < b.count(); ++i)
            for (uint32_t n = 0; n < std::min<uint32_t>(zs[i].count, 64); ++n)   // side by side, a metre apart
                g.zombieSpawns.push_back(v3(at[i].position) + V3{(float)n, 0, 0});
    });
    return found;
}

// The editor's Play from Here or from Selection (engGetPlayStart): the
// player starts there instead, and Try again brings him back there. A chosen
// PlayerSpawn is itself, its yaw included; the camera's eye puts his eye
// there. False when the session starts as the scene says.
bool playStart(Game& g) {
    EngPlayStart s = ENG_INIT(EngPlayStart);
    if (engGetPlayStart(g.world.get(), &s) != ENG_OK) return false;
    g.player.spawn = v3(s.position);
    g.player.spawnYaw = s.yaw_degrees * 3.14159265f / 180.0f;
    if (s.from_camera) g.player.spawn.y -= tune::kEyeHeight;
    else if (s.entity) {
        eng::Entity chosen = g.world.entity(s.entity);
        if (eng::Result<PlayerSpawn> ps = chosen.get(g.playerSpawn); ps)
            g.player.spawnYaw = ps->yaw_degrees * 3.14159265f / 180.0f;
    }
    return true;
}

// The zombies' paths: a mesh baked from the world's static bodies, for a
// capsule the size of theirs (core.CharacterController's defaults).
bool bakeNav(Game& g) {
    EngNavBuildDesc nd = ENG_INIT(EngNavBuildDesc);
    nd.agent_radius = 0.3f;
    nd.agent_height = 1.8f;
    nd.agent_max_climb = 0.3f;
    nd.agent_max_slope = 45;
    nd.cell_size = 0.25f;
    return ok(engNavBuild(g.world.get(), &nd), "the navigation mesh");
}

}  // namespace

bool changeArea(Game& g, const char* scene) {
    if (!scene || !*scene) return false;
    const std::string path = std::string("scenes/") + scene + ".cooked";
    EngScene next = 0;
    if (!ok(engChangeScene(g.world.get(), path.c_str(), &next), "the next area")) return false;
    // Its markers. An area with no PlayerSpawn leaves him where he stood.
    const V3 here = g.player.spawn;
    if (!readSpawns(g)) {
        engLog(ENG_LOG_WARN, "last_rotor", "the next area has no rotor.PlayerSpawn: the player stays where he was");
        g.player.spawn = here;
    }
    // Its ground: the scene's own mesh, or one baked now.
    if (engNavReady(g.world.get()) != ENG_TRUE) bakeNav(g);
    Player& p = g.player;
    ok(engTeleport(g.world.get(), p.body, ev(p.spawn)), "into the next area");
    p.yaw = p.spawnYaw;
    p.pitch = 0;
    respawnZombies(g);
    char line[160];
    std::snprintf(line, sizeof line, "the next area: %s, %zu zombies; health %d, %d killed", scene, g.zombies.size(),
                  (int)(p.health + 0.5f), p.kills);
    engLog(ENG_LOG_INFO, "last_rotor", line);
    return true;
}

namespace {

struct Kit {
    using PerWorld = Game;
    // All of the game's components, so the ones a designer places (the spawns,
    // the exit) are in the editor's world from the kit's load, before a first
    // Play (WO-126). IN THE ORDER components() registers them: the world hash
    // numbers components by registration order (sim_hash.h), and a committed
    // take (takes/bot.take) holds hashes, so another order is another world.
    using Components = eng::Components<Zombie, PlayerSpawn, ZombieSpawn, Exit, Survivor>;

    eng::Result<void> start(eng::World w, Game& g) {
        g.world = w;
        if (!components(g) || !looks(g)) return eng::Error{ENG_ERROR_INTERNAL, "the game could not start (see the log)"};
        // An authored area places its own spawns; a world with none is
        // given the town square, which places them too.
        const bool authored = readSpawns(g);
        if (!authored && !(buildLevel(g) && readSpawns(g)))
            return eng::Error{ENG_ERROR_INTERNAL, "no PlayerSpawn, and the town square could not be built"};
        const bool fromHere = playStart(g);
        g.player.yaw = g.player.spawnYaw;
        if (!bakeNav(g) || !spawnPlayer(g))
            return eng::Error{ENG_ERROR_INTERNAL, "the game could not start (see the log)"};
        declareIntents(g);
        respawnZombies(g);
        addPlayerSystems(g);
        addZombieSystems(g);
#if LAST_ROTOR_KIT_UI
        // In the editor: the screens, built each frame onto the Game View,
        // which is the game's screen there (the program's loop calls uiFrame
        // itself). Play starts on the title, as the game does; Play from Here
        // starts playing where the editor said. Quit stops Play.
        g.ui.available = kitUi();
        g.ui.screen = g.ui.shown = fromHere ? Screen::Playing : Screen::Title;
        if (g.ui.available) {
            eng::SystemOptions o;
            o.name = "rotor.ui";
            o.phase = ENG_PHASE_LATE_UPDATE;
            g.systems.push_back(eng::System::every(g.world, o, [&g](const eng::Step&) {
                uiFrame(g);
                if (!g.ui.available) return;
                applyScreen(g);
                if (g.ui.quit) {
                    g.ui.quit = false;
                    EngEngine* engine = nullptr;
                    if (engGetWorldEngine(g.world.get(), &engine) == ENG_OK) engRequestQuit(engine);
                }
            }));
            if (!g.systems.back()) ok(g.systems.back().error().code, "the UI system");
        }
#endif
        games().emplace_back(w.get(), &g);
        char line[160];
        std::snprintf(line, sizeof line, "started: %s, %zu zombies%s", authored ? "the scene's area" : "the town square (the scene has no rotor.PlayerSpawn)",
                      g.zombies.size(), fromHere ? ", the player where the editor said" : "");
        engLog(ENG_LOG_INFO, "last_rotor", line);
        return {};
    }

    void stop(eng::World w, Game& g) {
        auto& all = games();
        all.erase(std::remove_if(all.begin(), all.end(), [&](const auto& e) { return e.first == w.get(); }), all.end());
        g.systems.clear();   // before the world goes
        unloadLooks(g);
    }
};

}  // namespace

const EngModuleDesc* rotorModule() { return eng::module<Kit>("last_rotor", "0.1"); }

Game* gameOf(EngWorld* world) {
    for (const auto& [w, g] : games())
        if (w == world) return g;
    return nullptr;
}

}  // namespace rotor
