// ── The Last Rotor (WO-124) — main: the engine, the window, the loop ────────
//
//   sample_last_rotor                 play
//   sample_last_rotor --frames 300    quit after 300 frames (a smoke run)
//   sample_last_rotor --headless      no window, nothing drawn (with --frames)
//   sample_last_rotor --autoplay      a bot plays: turns, walks in, shoots
//   sample_last_rotor --expect-kills N   fail (exit 1) unless the player ends
//                                        alive with at least N killed (ctest)
//
// WASD walk, mouse look, Shift sprint, Space jump, left mouse fire, R reload,
// Escape pauses. Code-first: no project yet, so the input is the engine's
// default actions and the level is built in code (level.cpp). Without game UI
// (headless, or a build without it) there is no title: play starts at once,
// Escape frees the mouse and the window's title is the HUD.
#include "game.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace rotor {

bool ok(EngResult r, const char* what) {
    if (r == ENG_OK) return true;
    std::fprintf(stderr, "last_rotor: %s failed (%d): %s\n", what, (int)r, engGetLastErrorMessage());
    return false;
}

namespace {

struct Loop {
    Game* game = nullptr;
    EngWindow window = 0;
    long framesLeft = -1;   // < 0: until the window closes
    double titleClock = 0;
    char lastTitle[160] = "";
};

// The HUD for now: the window's title.
void showStatus(Loop& l, EngEngine* engine) {
    const Player& p = l.game->player;
    char title[160];
    if (p.dead)
        std::snprintf(title, sizeof title, "The Last Rotor  |  GAME OVER (%d killed)  |  Space to try again", p.kills);
    else
        std::snprintf(title, sizeof title, "The Last Rotor  |  HP %d  |  %d / %d%s  |  killed %d",
                      (int)(p.health + 0.5f), p.magazine, p.reserve, p.reloadLeft > 0 ? "  RELOADING" : "", p.kills);
    if (std::strcmp(title, l.lastTitle) == 0) return;
    std::memcpy(l.lastTitle, title, sizeof title);
    engSetWindowTitle(engine, l.window, title);
}

// What the screen asks of the engine: paused or not, the mouse captured or not.
void applyScreen(Game& g) {
    EngWorld* w = g.world.get();
    const Screen s = g.ui.screen;
    const bool paused = s == Screen::Title || s == Screen::Paused;
    if ((engIsSimulationPaused(w) == ENG_TRUE) != paused) {
        // Before the first step there is no simulation to pause: the first
        // frame's step runs, and the next frame pauses it.
        const EngResult r = engSetSimulationPaused(w, paused ? ENG_TRUE : ENG_FALSE);
        if (r != ENG_ERROR_UNSUPPORTED) ok(r, "pause or resume");
    }
    // The title looks over the square from its own camera; play, through the eyes.
    const bool fromTitle = s == Screen::Title;
    auto primary = [&](EngEntity e, bool on) {
        eng::Entity en = g.world.entity(e);
        eng::Result<EngCamera> c = en.get(g.camera);
        if (c && (c->is_primary != 0) != on) {
            c->is_primary = on ? 1 : 0;
            en.set(g.camera, *c);
        }
    };
    if (g.titleCamera) {
        primary(g.titleCamera, fromTitle);
        primary(g.player.camera, !fromTitle);
    }
    const bool capture = s == Screen::Playing;
    if ((engIsCursorCaptured(w) == ENG_TRUE) != capture) engSetCursorCaptured(w, capture ? ENG_TRUE : ENG_FALSE);
}

void frame(void* user, EngEngine* engine) {
    Loop& l = *static_cast<Loop*>(user);
    Game& g = *l.game;
    EngWorld* w = g.world.get();
    uiFrame(g);
    if (g.ui.available) {
        applyScreen(g);
        if (g.ui.quit) engRequestQuit(engine);
    } else {
        // No UI: the device, not the intent; freeing the mouse changes no simulation.
        EngActionState esc = ENG_INIT(EngActionState);
        if (engGetActionState(w, "ToggleCursor", &esc) == ENG_OK && esc.pressed)
            engSetCursorCaptured(w, engIsCursorCaptured(w) ? ENG_FALSE : ENG_TRUE);
        EngActionState fire = ENG_INIT(EngActionState);
        if (!engIsCursorCaptured(w) && engGetActionState(w, "Fire", &fire) == ENG_OK && fire.pressed)
            engSetCursorCaptured(w, ENG_TRUE);
        if (l.window) showStatus(l, engine);
    }
    if (l.framesLeft >= 0 && l.framesLeft-- == 0) engRequestQuit(engine);
}

}  // namespace
}  // namespace rotor

int main(int argc, char** argv) {
    using namespace rotor;
    long frames = -1, expectKills = -1;
    bool headless = false, autoplay = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--frames") == 0 && i + 1 < argc) frames = std::strtol(argv[++i], nullptr, 10);
        else if (std::strcmp(argv[i], "--headless") == 0) headless = true;
        else if (std::strcmp(argv[i], "--autoplay") == 0) autoplay = true;
        else if (std::strcmp(argv[i], "--expect-kills") == 0 && i + 1 < argc) expectKills = std::strtol(argv[++i], nullptr, 10);
        else {
            std::fprintf(stderr, "usage: %s [--frames N] [--headless] [--autoplay] [--expect-kills N]\n", argv[0]);
            return 2;
        }
    }
    if (headless && frames < 0) frames = 600;

    eng::Result<eng::Engine> engine = eng::Engine::create({"The Last Rotor"});
    if (!ok(engine, "the engine")) return 1;
    Loop loop;
    if (!headless) {
        EngWindowDesc wd{};
        wd.title = "The Last Rotor";
        wd.width = 1600;
        wd.height = 900;
        eng::Result<EngWindow> window = engine->openWindow(wd);
        if (!ok(window, "the window")) return 1;
        loop.window = *window;
    }
    eng::Result<eng::OwnedWorld> world = eng::OwnedWorld::create(*engine);
    if (!ok(world, "the world")) return 1;

    int code = 0;
    {
        Game g;
        g.world = **world;
        g.autoplay = autoplay;
        auto find = [&](auto& out, auto r, const char* what) {
            if (!ok(r, what)) return false;
            out = *r;
            return true;
        };
        if (!find(g.transform, g.world.component<EngTransform>(), "core.Transform") ||
            !find(g.camera, g.world.component<EngCamera>(), "core.Camera") ||
            !find(g.light, g.world.component<EngLight>(), "core.Light") ||
            !find(g.renderer, g.world.component<EngMeshRenderer>(), "core.MeshRenderer") ||
            !find(g.rigidBody, g.world.component<EngRigidBody>(), "core.RigidBody") ||
            !find(g.controller, g.world.component<EngCharacterController>(), "core.CharacterController") ||
            !find(g.characterState, g.world.component<EngCharacterState>(), "core.CharacterState") ||
            !find(g.zombie, g.world.component<Zombie>(), "rotor.Zombie"))
            code = 1;
        // The same handles headless: a body is sized from its mesh either way.
        EngWorld* w = g.world.get();
        if (code == 0 && !(ok(engGetPrimitiveMesh(w, ENG_PRIMITIVE_CUBE, &g.mesh.cube), "the cube") &&
                           ok(engGetPrimitiveMesh(w, ENG_PRIMITIVE_PLANE, &g.mesh.plane), "the plane") &&
                           ok(engGetPrimitiveMesh(w, ENG_PRIMITIVE_SPHERE, &g.mesh.sphere), "the sphere")))
            code = 1;
        // The looks: linear colour, roughness, metallic. The bulb is past 1, so
        // it reads as lit in the dark.
        auto look = [&](uint32_t& out, EngVec3 color, float roughness, float metallic, const char* what) {
            const EngMaterialDesc d{sizeof d, color, roughness, metallic};
            return ok(engCreateMaterial(w, &d, &out), what);
        };
        if (code == 0 && !(look(g.look.asphalt, {0.09f, 0.09f, 0.1f}, 0.95f, 0, "asphalt") &&
                           look(g.look.brick, {0.32f, 0.13f, 0.09f}, 0.9f, 0, "brick") &&
                           look(g.look.plaster, {0.3f, 0.28f, 0.25f}, 0.85f, 0, "plaster") &&
                           look(g.look.rust, {0.35f, 0.17f, 0.08f}, 0.6f, 0.7f, "rust") &&
                           look(g.look.wood, {0.36f, 0.24f, 0.13f}, 0.8f, 0, "wood") &&
                           look(g.look.skin, {0.32f, 0.4f, 0.26f}, 0.7f, 0, "sick skin") &&
                           look(g.look.rags, {0.16f, 0.14f, 0.12f}, 0.95f, 0, "rags") &&
                           look(g.look.bulb, {4.0f, 3.0f, 1.6f}, 0.3f, 0, "a bulb")))
            code = 1;

        // The zombies' paths: a mesh baked from the level's static blocks, for
        // a capsule the size of theirs (core.CharacterController's defaults).
        auto bakeNav = [&] {
            EngNavBuildDesc nd = ENG_INIT(EngNavBuildDesc);
            nd.agent_radius = 0.3f;
            nd.agent_height = 1.8f;
            nd.agent_max_climb = 0.3f;
            nd.agent_max_slope = 45;
            nd.cell_size = 0.25f;
            return ok(engNavBuild(w, &nd), "the navigation mesh");
        };
        if (code == 0 && buildLevel(g) && bakeNav() && spawnPlayer(g)) {
            respawnZombies(g);
            addPlayerSystems(g);
            addZombieSystems(g);
            loop.game = &g;
            loop.framesLeft = frames;
            // With a window and game UI: the title first, unless a bot plays.
            g.ui.available = !headless && LAST_ROTOR_UI;
            g.ui.screen = g.ui.available && !autoplay ? Screen::Title : Screen::Playing;
            if (!headless && !g.ui.available) engSetCursorCaptured(w, ENG_TRUE);
            if (headless) {
                // A fixed clock, faster than real time: the same run every time.
                while (engine->running() && code == 0) {
                    frame(&loop, engine->get());
                    if (engine->running() && !ok(engine->step(1.0 / 60.0), "a step")) code = 1;
                }
            } else if (!ok(engine->run([&](eng::Engine& e) { frame(&loop, e.get()); }), "the loop")) {
                code = 1;
            }
            std::printf("last_rotor: %s, %d killed, health %d\n", g.player.dead ? "dead" : "alive", g.player.kills,
                        (int)g.player.health);
            if (expectKills >= 0 && (g.player.dead || g.player.kills < expectKills)) {
                std::fprintf(stderr, "last_rotor: expected to end alive with at least %ld killed\n", expectKills);
                code = 1;
            }
        } else {
            code = 1;
        }
        g.systems.clear();   // before the world goes
    }
    return code;
}
