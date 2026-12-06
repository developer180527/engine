// ── The Last Rotor (WO-124) — main: the engine, the window, the loop ────────
//
//   sample_last_rotor                 play
//   sample_last_rotor --frames 300    quit after 300 frames (a smoke run)
//   sample_last_rotor --headless      no window, nothing drawn (with --frames)
//   sample_last_rotor --autoplay      a bot plays: turns, walks in, shoots
//
// WASD walk, mouse look, Shift sprint, Space jump, left mouse fire, R reload,
// Escape frees the mouse. Code-first: no project yet, so the input is the
// engine's default actions and the level is built in code (level.cpp).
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
        std::snprintf(title, sizeof title, "The Last Rotor  |  YOU DIED (%d killed)  |  Space to try again", p.kills);
    else
        std::snprintf(title, sizeof title, "The Last Rotor  |  HP %d  |  %d / %d%s  |  killed %d",
                      (int)(p.health + 0.5f), p.magazine, p.reserve, p.reloadLeft > 0 ? "  RELOADING" : "", p.kills);
    if (std::strcmp(title, l.lastTitle) == 0) return;
    std::memcpy(l.lastTitle, title, sizeof title);
    engSetWindowTitle(engine, l.window, title);
}

void frame(void* user, EngEngine* engine) {
    Loop& l = *static_cast<Loop*>(user);
    EngWorld* w = l.game->world.get();
    // The device, not the intent: freeing the mouse changes no simulation.
    EngActionState esc = ENG_INIT(EngActionState);
    if (engGetActionState(w, "ToggleCursor", &esc) == ENG_OK && esc.pressed)
        engSetCursorCaptured(w, engIsCursorCaptured(w) ? ENG_FALSE : ENG_TRUE);
    EngActionState fire = ENG_INIT(EngActionState);
    if (!engIsCursorCaptured(w) && engGetActionState(w, "Fire", &fire) == ENG_OK && fire.pressed)
        engSetCursorCaptured(w, ENG_TRUE);
    if (l.window) showStatus(l, engine);
    if (l.framesLeft >= 0 && l.framesLeft-- == 0) engRequestQuit(engine);
}

}  // namespace
}  // namespace rotor

int main(int argc, char** argv) {
    using namespace rotor;
    long frames = -1;
    bool headless = false, autoplay = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--frames") == 0 && i + 1 < argc) frames = std::strtol(argv[++i], nullptr, 10);
        else if (std::strcmp(argv[i], "--headless") == 0) headless = true;
        else if (std::strcmp(argv[i], "--autoplay") == 0) autoplay = true;
        else {
            std::fprintf(stderr, "usage: %s [--frames N] [--headless] [--autoplay]\n", argv[0]);
            return 2;
        }
    }
    if (headless && frames < 0) frames = 600;

    EngEngineDesc desc = ENG_INIT(EngEngineDesc);
    desc.api_version = ENG_API_VERSION;
    desc.app_name = "The Last Rotor";
    EngEngine* engine = nullptr;
    if (!ok(engCreateEngine(&desc, &engine), "the engine")) return 1;

    Loop loop;
    if (!headless) {
        EngWindowDesc wd = ENG_INIT(EngWindowDesc);
        wd.title = "The Last Rotor";
        wd.width = 1600;
        wd.height = 900;
        if (!ok(engCreateWindow(engine, &wd, &loop.window), "the window")) return 1;
    }
    EngWorld* world = nullptr;
    if (!ok(engCreateWorld(engine, nullptr, &world), "the world")) return 1;

    int code = 0;
    {
        Game g;
        g.world = eng::World(world);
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
        // Headless has no meshes (UNSUPPORTED): the level is bodies alone.
        engGetPrimitiveMesh(world, ENG_PRIMITIVE_CUBE, &g.mesh.cube);
        engGetPrimitiveMesh(world, ENG_PRIMITIVE_PLANE, &g.mesh.plane);
        engGetPrimitiveMesh(world, ENG_PRIMITIVE_SPHERE, &g.mesh.sphere);

        if (code == 0 && buildLevel(g) && spawnPlayer(g)) {
            respawnZombies(g);
            addPlayerSystems(g);
            addZombieSystems(g);
            loop.game = &g;
            loop.framesLeft = frames;
            if (!headless) engSetCursorCaptured(world, ENG_TRUE);
            if (headless) {
                // A fixed clock: the same run every time, as fast as it computes.
                while (engIsRunning(engine) && code == 0) {
                    frame(&loop, engine);
                    if (engIsRunning(engine) && !ok(engStepWithDelta(engine, 1.0 / 60.0, nullptr), "a step")) code = 1;
                }
            } else if (!ok(engRun(engine, frame, &loop), "the loop")) {
                code = 1;
            }
            std::printf("last_rotor: %s, %d killed, health %d\n", g.player.dead ? "dead" : "alive", g.player.kills,
                        (int)g.player.health);
        } else {
            code = 1;
        }
        g.systems.clear();   // before the world goes
    }
    engDestroyWorld(world);
    engDestroyEngine(engine);
    return code;
}
