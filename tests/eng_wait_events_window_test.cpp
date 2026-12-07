// eng_wait_events_window_test — engWaitEvents' timeouts and engStep's wait,
// with a real window, on either backend (review of WO-061). Label `gui`: it
// needs a display; skips (77) without one.
//
//   1. 0 does not wait; 0.25 s waits about that long
//   2. negative, infinite, and longer-than-SDL-can-count all wait until an
//      event (one is posted from another thread after 0.3 s). On SDL3 the last
//      two were undefined conversions to Sint32 (UBSan), and infinity aborted
//      a debug GLFW build on GLFW's own assert.
//   3. NaN is refused, without waiting
//   4. SDL3: minimised, engStep's wait takes OS events off the queue, and the
//      host's next pump still gets every one (a restore, here)
//   5. ENG_PACING_HOST: engSetFrameCap and EngStepInfo.next_frame_seconds
//   6. a running world at rest presents nothing and still steps at 60 Hz
// A watchdog fails the test, instead of hanging it, if any wait never ends.
#include <eng/engine.h>

#include "capi/eng_internal.h"
#include "runtime/platform/platform.h"
#include "runtime/runtime.h"

#if defined(ENGINE_WINDOW_BACKEND_SDL3)
#include <SDL3/SDL.h>
#else
#include <GLFW/glfw3.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <thread>

static int g_bad = 0;
#define CHECK(c, ...) do { std::printf((c) ? "  ok    " : "  FAIL  "); std::printf(__VA_ARGS__); \
                           std::printf("\n"); if (!(c)) ++g_bad; } while (0)

static double wall() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

static void postEvent() {   // thread-safe on both backends
#if defined(ENGINE_WINDOW_BACKEND_SDL3)
    SDL_Event ev{}; ev.type = SDL_EVENT_USER; SDL_PushEvent(&ev);
#else
    glfwPostEmptyEvent();
#endif
}

static void drain(EngEngine* e) {
    engPumpEvents(e);
    EngEvent ev = ENG_INIT(EngEvent);
    while (engNextEvent(e, &ev)) ev.struct_size = sizeof ev;
}

// Seconds engWaitEvents(timeout) took, with an event posted after `wakeAfter`
// (none if negative).
static double timedWait(EngEngine* e, double timeout, double wakeAfter, EngResult* r) {
    drain(e);
    std::thread waker;
    if (wakeAfter >= 0)
        waker = std::thread([wakeAfter] {
            std::this_thread::sleep_for(std::chrono::duration<double>(wakeAfter));
            postEvent();
        });
    const double t0 = wall();
    *r = engWaitEvents(e, timeout);
    const double took = wall() - t0;
    if (waker.joinable()) waker.join();
    return took;
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("eng_wait_events_window_test (%s)\n", windowBackendName());
    EngEngineDesc d = ENG_INIT(EngEngineDesc);
    d.api_version = ENG_API_VERSION;
    d.app_name = "eng_wait_events_window_test";
    EngEngine* e = nullptr;
    if (engCreateEngine(&d, &e) != ENG_OK) { std::printf("FAIL create: %s\n", engGetLastErrorMessage()); return 1; }
    EngWindowCapabilities caps = ENG_INIT(EngWindowCapabilities);
    engGetWindowCapabilities(e, &caps);
    if (caps.max_windows == 0) { std::printf("SKIP no display\n"); engDestroyEngine(e); return 77; }
    EngWindowDesc wd = ENG_INIT(EngWindowDesc);
    wd.title = "eng_wait_events_window_test"; wd.width = 320; wd.height = 200;
    EngWindow w = 0;
    if (engCreateWindow(e, &wd, &w) != ENG_OK) {
        std::printf("SKIP no window: %s\n", engGetLastErrorMessage()); engDestroyEngine(e); return 77;
    }
    engSetPrimaryWindow(e, w);
    engStep(e, nullptr);   // starts the engine
    for (int i = 0; i < 20; ++i) { engWaitEvents(e, 0.01); drain(e); }

    std::atomic<bool> finished{false};
    std::thread dog([&] {
        const double t0 = wall();
        while (!finished && wall() - t0 < 20.0) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        if (!finished) { std::printf("  FAIL  a wait never ended (20 s)\n"); std::_Exit(1); }
    });

    // 1. Finite timeouts. Something may wake a wait early (the OS sends
    //    windows events), so only "not longer than asked" is exact.
    EngResult r;
    double t = timedWait(e, 0.0, -1, &r);
    CHECK(r == ENG_OK && t < 0.05, "0 does not wait (%.1f ms)", t * 1000);
    t = timedWait(e, 0.25, -1, &r);
    CHECK(r == ENG_OK && t < 0.40, "0.25 s waits no longer than that (%.1f ms)", t * 1000);

    // 2. Until an event.
    const double inf = std::numeric_limits<double>::infinity();
    const struct { double v; const char* name; } forever[] = {{-1.0, "-1"}, {inf, "infinity"}, {1e10, "1e10 s"}};
    for (const auto& f : forever) {
        t = timedWait(e, f.v, 0.3, &r);
        CHECK(r == ENG_OK && t < 2.0, "%s waits until an event and returns with it (%.1f ms)", f.name, t * 1000);
    }

    // 3. NaN.
    t = timedWait(e, std::numeric_limits<double>::quiet_NaN(), -1, &r);
    CHECK(r == ENG_ERROR_INVALID_ARGUMENT && t < 0.05, "NaN is refused without waiting (%d, %.1f ms)", (int)r, t * 1000);

#if defined(ENGINE_WINDOW_BACKEND_SDL3)
    // 4. engStep's wait while minimised.
    IPlatform& plat = engInternalRuntime(e)->platform();
    auto* win = (SDL_Window*)plat.backendWindowHandle();
    SDL_MinimizeWindow(win);
    WindowState st;
    const double until = wall() + 3;
    do { engWaitEvents(e, 0.05); plat.windowState(st); } while (!st.unseen() && wall() < until);
    if (!st.unseen()) {
        std::printf("  skip  the OS did not minimise the window\n");
    } else {
        drain(e);
        SDL_RestoreWindow(win);
        int restored = 0;
        for (int i = 0; i < 60 && !restored; ++i) {
            engStep(e, nullptr);          // waits for events while unseen
            if (i % 3 != 2) continue;     // the host pumps every third step
            engPumpEvents(e);
            EngEvent ev = ENG_INIT(EngEvent);
            while (engNextEvent(e, &ev)) {
                if (ev.type == ENG_EVENT_WINDOW_MINIMISED_CHANGED && ev.a == 0) restored = 1;
                ev.struct_size = sizeof ev;
            }
        }
        CHECK(restored, "minimised, engStep's wait loses no event: the restore reaches the host's pump");
    }
#endif
    // 5. Host pacing is told when the next frame is due, and never sleeps.
    //    Sleeping exactly that long holds the cap.
    {
        engDestroyEngine(e);
        e = nullptr;
        d.pacing = ENG_PACING_HOST;
        CHECK(engCreateEngine(&d, &e) == ENG_OK, "a host-paced engine");
        CHECK(engSetFrameCap(e, std::numeric_limits<double>::quiet_NaN(), 0) == ENG_ERROR_INVALID_ARGUMENT &&
              engSetFrameCap(e, -1, 0) == ENG_ERROR_INVALID_ARGUMENT &&
              engSetFrameCap(e, 0, inf) == ENG_ERROR_INVALID_ARGUMENT &&
              engSetFrameCap(nullptr, 30, 0) == ENG_ERROR_INVALID_ARGUMENT, "bad caps are refused");
        CHECK(engSetFrameCap(e, 30, 0) == ENG_OK, "a cap before the first step is kept");
        if (engCreateWindow(e, &wd, &w) == ENG_OK) {
            engSetPrimaryWindow(e, w);
            EngStepInfo si = ENG_INIT(EngStepInfo);
            for (int i = 0; i < 20; ++i) { engPumpEvents(e); engStep(e, &si); }
            CHECK(si.frame_rate > 29 && si.frame_rate < 31, "frame_rate reports the cap (%.2f)", si.frame_rate);
            double start = wall(); int n = 0; double longest = 0;
            while (wall() - start < 1.0) {
                engPumpEvents(e);
                engStep(e, &si);
                longest = std::max(longest, si.next_frame_seconds);
                std::this_thread::sleep_for(std::chrono::duration<double>(si.next_frame_seconds));
                ++n;
            }
            CHECK(n >= 26 && n <= 32, "sleeping next_frame_seconds holds 30 fps (%d frames)", n);
            CHECK(longest > 0.005 && longest < 0.05, "the longest wait asked for is %.1f ms", longest * 1000);
            engSetFrameCap(e, 20, 0);
            engStep(e, &si);
            CHECK(si.frame_rate > 19 && si.frame_rate < 21, "a new cap applies at the next step (%.2f)", si.frame_rate);
            // A caller built before these fields existed is not written past.
            EngStepInfo old = ENG_INIT(EngStepInfo);
            old.struct_size = (uint32_t)offsetof(EngStepInfo, frame_rate);
            old.frame_rate = -7; old.next_frame_seconds = -7;
            engStep(e, &old);
            CHECK(old.frame_rate == -7 && old.next_frame_seconds == -7, "an older EngStepInfo is not written past its size");
            // 6. A running world at rest draws nothing, and still steps: the
            //    wait is for the next step, not for input. Waiting for input
            //    froze game time until the keep-alive (review, 2026-12-08).
            engSetFrameCap(e, 0, 0);
            for (int i = 0; i < 10; ++i) { engPumpEvents(e); engStep(e, &si); }   // past the starting frames
            uint64_t steps = 0; int drawn = 0; longest = 0;
            start = wall();
            while (wall() - start < 1.0) {
                engPumpEvents(e);
                engStep(e, &si);
                steps += si.simulation_steps;
                drawn += si.windows_presented ? 1 : 0;
                longest = std::max(longest, si.next_frame_seconds);
                std::this_thread::sleep_for(std::chrono::duration<double>(si.next_frame_seconds));
            }
            CHECK(drawn <= 2, "a world at rest is not drawn (%d frames presented in 1 s)", drawn);
            CHECK(steps >= 55 && steps <= 62, "and steps on at the sim's rate (%llu steps in 1 s)", (unsigned long long)steps);
            CHECK(longest < 0.02, "the wait is for the next step: at most %.1f ms", longest * 1000);
        }
    }
    finished = true;
    dog.join();
    engDestroyEngine(e);
    std::printf(g_bad ? "FAILED (%d)\n" : "PASSED (%d failures)\n", g_bad);
    return g_bad ? 1 : 0;
}
