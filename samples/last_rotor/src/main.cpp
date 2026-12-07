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
// Escape pauses. Code-first: no project, so the input is the engine's default
// actions. The game is a module linked in (module.cpp): it builds the town
// square in code (level.cpp) when the world starts. Without game UI
// (headless, or a build without it) there is no title: play starts at once,
// Escape frees the mouse and the window's title is the HUD.
#include "game.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace rotor {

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
    // The game over pauses too: the zombies stop when the player dies, so a
    // running simulation only redrew one picture (5 % of a core). Try again
    // resumes it, since the respawn happens in a step.
    const bool paused = s == Screen::Title || s == Screen::Paused || (s == Screen::Dead && !g.restart);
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

    // The game is a module (module.cpp): started with the world, where it
    // builds the town square, the player and the zombies.
    eng::EngineOptions eo;
    eo.appName = "The Last Rotor";
    eo.modules = {rotorModule()};
    eng::Result<eng::Engine> engine = eng::Engine::create(eo);
    if (!ok(engine, "the engine")) return 1;
    Loop loop;
    if (!headless) {
        // Fullscreen only, on every platform: the primary monitor at its own
        // mode, and the OS's fullscreen button and shortcuts do nothing.
        // The project (samples/last_rotor/project) says the same in its
        // "window" block, for the editor's Game View.
        EngWindowDesc wd = ENG_INIT(EngWindowDesc);
        wd.title = "The Last Rotor";
        wd.mode = ENG_WINDOW_MODE_BORDERLESS_FULLSCREEN;
        wd.flags = ENG_WINDOW_NO_USER_MODE_CHANGE;
        eng::Result<EngWindow> window = engine->openWindow(wd);
        if (!ok(window, "the window")) return 1;
        loop.window = *window;
    }
    eng::Result<eng::OwnedWorld> world = eng::OwnedWorld::create(*engine);
    if (!ok(world, "the world")) return 1;
    Game* game = gameOf((**world).get());
    if (!game) {
        std::fprintf(stderr, "last_rotor: the game did not start with the world\n");
        return 1;
    }

    int code = 0;
    Game& g = *game;
    g.autoplay = autoplay;
    loop.game = &g;
    loop.framesLeft = frames;
    // With a window and game UI: the title first, unless a bot plays.
    g.ui.available = !headless && LAST_ROTOR_UI;
    g.ui.screen = g.ui.available && !autoplay ? Screen::Title : Screen::Playing;
    EngWorld* w = (**world).get();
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
    return code;
}
