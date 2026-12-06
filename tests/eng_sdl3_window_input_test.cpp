// ── eng_sdl3_window_input_test — a program's window input on SDL3 (BUG-0260) ─
// A program on the C API with an SDL3 window got no keyboard, mouse or wheel:
// the player could not move (The Last Rotor, 2026-12-06). engine startup and
// engStep skipped the window input source on SDL3 ("inert until the SDL3
// window input source lands"); it had landed, and the editor used it.
//
// Keys and buttons are SDL's own state, which only a real device sets, so the
// wheel stands in: it goes through the same input source (installed by
// InputSystem::init, fed by the platform's pump) into the actions, here the
// default Zoom. A synthesized wheel event, then one step: Zoom moved.
// Label gui: it needs a display; skips (77) without one.
#include <eng/engine.h>

#include <SDL3/SDL.h>
#include "runtime/input/input_system.h"

#include <cmath>
#include <cstdio>

static int g_bad = 0;
#define CHECK(c, ...) do { std::printf((c) ? "  ok    " : "  FAIL  "); std::printf(__VA_ARGS__); \
                           std::printf("\n"); if (!(c)) ++g_bad; } while (0)

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("eng_sdl3_window_input_test\n");
    EngEngineDesc d = ENG_INIT(EngEngineDesc);
    d.api_version = ENG_API_VERSION;
    d.app_name = "eng_sdl3_window_input_test";
    EngEngine* e = nullptr;
    if (engCreateEngine(&d, &e) != ENG_OK) { std::printf("FAIL create: %s\n", engGetLastErrorMessage()); return 1; }
    EngWindowCapabilities caps = ENG_INIT(EngWindowCapabilities);
    engGetWindowCapabilities(e, &caps);
    if (caps.max_windows == 0) { std::printf("SKIP no display\n"); engDestroyEngine(e); return 77; }
    EngWindowDesc wd = ENG_INIT(EngWindowDesc);
    wd.title = "eng_sdl3_window_input_test"; wd.width = 320; wd.height = 200;
    EngWindow w = 0;
    if (engCreateWindow(e, &wd, &w) != ENG_OK) {
        std::printf("SKIP no window: %s\n", engGetLastErrorMessage()); engDestroyEngine(e); return 77;
    }
    engSetPrimaryWindow(e, w);
    EngWorld* world = nullptr;
    const EngResult made = engCreateWorld(e, nullptr, &world);   // once: CHECK evaluates twice
    CHECK(made == ENG_OK && world, "a world");
    for (int i = 0; i < 5; ++i) { engPumpEvents(e); engStepWithDelta(e, 1.0 / 60.0, nullptr); }

    EngActionState zoom = ENG_INIT(EngActionState);
    const EngResult rest = engGetActionState(world, "Zoom", &zoom);
    CHECK(rest == ENG_OK && zoom.x == 0.0f, "Zoom at rest (%g; %d %s)", zoom.x, (int)rest,
          rest == ENG_OK ? "" : engGetLastErrorMessage());

    int count = 0;
    SDL_Window** windows = SDL_GetWindows(&count);
    CHECK(windows && count > 0, "the SDL window (%d)", count);
    SDL_Event ev{};
    ev.type = SDL_EVENT_MOUSE_WHEEL;
    ev.wheel.windowID = (windows && count > 0) ? SDL_GetWindowID(windows[0]) : 0;
    ev.wheel.x = 0.0f;
    ev.wheel.y = 3.0f;
    ev.wheel.direction = SDL_MOUSEWHEEL_NORMAL;
    SDL_free(windows);
    const bool pushed = SDL_PushEvent(&ev);
    CHECK(pushed, "a wheel event pushed");

    engPumpEvents(e);
    engStepWithDelta(e, 1.0 / 60.0, nullptr);
    const float scrolled = InputSystem::get().scrollDeltaY();
    CHECK(scrolled == 3.0f, "the window input source got the wheel (%g)", scrolled);
    // Input reaches the simulation by fixed step: an event newer than this
    // step's input boundary is the next step's. The largest Zoom over a few.
    float most = 0.0f;
    EngResult read = ENG_OK;
    for (int i = 0; i < 6; ++i) {
        if (i) { engPumpEvents(e); engStepWithDelta(e, 1.0 / 60.0, nullptr); }
        zoom = ENG_INIT(EngActionState);
        read = engGetActionState(world, "Zoom", &zoom);
        if (std::fabs(zoom.x) > std::fabs(most)) most = zoom.x;
    }
    if (InputSystem::get().windowFocused())
        CHECK(read == ENG_OK && std::fabs(most) > 0.0f, "the wheel reached the Zoom action (%g)", most);
    else
        std::printf("  --    the Zoom action: not checked, the window has no focus (a locked screen, another app in front)\n");

    engDestroyWorld(world);
    engDestroyEngine(e);
    std::printf(g_bad ? "\neng_sdl3_window_input_test: %d FAILURE(S)\n" : "\neng_sdl3_window_input_test: all passed\n", g_bad);
    return g_bad ? 1 : 0;
}
