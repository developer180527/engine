// The frame limiter in a real window (WO-061): the gate that turns red when an
// empty game spins. Label `gui`; skips (77) where there is no display. Focus is
// the OS's to give, so the unfocused check uses whichever state the window has.
#include "core/jobs/jobs.h"
#include "core/memory/mem.h"
#include "runtime/platform/platform.h"
#include "runtime/runtime.h"
#include "support/contract_runtime.h"

#include <SDL3/SDL.h>

#include "components/camera.h"
#include "core/transform.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <thread>
#include <vector>

static int g_bad = 0;
#define CHECK(c, ...) do { std::printf((c) ? "  ok    " : "  FAIL  "); std::printf(__VA_ARGS__); \
                           std::printf("\n"); if (!(c)) ++g_bad; } while (0)

static double wall() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
static double cpu() { return (double)std::clock() / CLOCKS_PER_SEC; }   // all threads, on POSIX

struct Run { double fps, cpuPercent; };
static Run empty(EngineRuntime& rt, double seconds) {
    float dt = 0;
    for (int i = 0; i < 20; ++i) { rt.frameBegin(dt); rt.frameEnd(); }   // settle
    const double t0 = wall(), c0 = cpu();
    int n = 0;
    while (wall() - t0 < seconds && rt.frameBegin(dt)) { rt.frameEnd(); ++n; }
    const double w = wall() - t0;
    return {n / w, 100.0 * (cpu() - c0) / w};
}

// OS events wake the wait, as they should, and the OS may send any number of
// them (a display changing brightness: 87 HDR events in a second). The gates
// below are on wake-ups nothing asked for, so these are subtracted.
static std::atomic<int> g_events{0};
static bool countEvent(void*, SDL_Event*) { ++g_events; return true; }

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("frame_pacing_window_test (%s)\n", windowBackendName());
    { auto probe = makeDefaultPlatform();
      if (!probe->windowControl() || probe->monitors().empty()) { std::printf("SKIP no display\n"); return 77; } }

    EngineConfig cfg;
    cfg.autoDetectProject = false; cfg.defaultScene = false; cfg.openAssetDatabase = false;
    auto owned = makeDefaultPlatform();
    IPlatform* plat = owned.get();
    EngineRuntime rt;
    ContractRuntime contract;   // forward-bgfx draws behind the contract only (WO-099)
    if (!contract.init(rt, cfg, std::move(owned))) { std::printf("FAIL the engine did not start\n"); return 1; }

    WindowState st;
    plat->pollEvents();
    plat->windowState(st);
    double refresh = 60;
    for (const MonitorDesc& m : plat->monitors())
        if (m.id == st.monitor && m.currentMode.refreshMilliHz > 0) refresh = m.currentMode.refreshMilliHz / 1000.0;

    // 1. Nothing drawn: held at the refresh, at little cost.
    const Run a = empty(rt, 3.0);
    CHECK(a.fps <= refresh * 1.05 && a.fps >= refresh * 0.5,
          "an empty game: %.1f fps on a %.0f Hz display", a.fps, refresh);
    CHECK(a.cpuPercent < 25.0, "and %.1f %% of a core (budget 25)", a.cpuPercent);

    // 2. The limiter alone, at a cap.
    rt.setFrameCap(30);
    const Run b = empty(rt, 2.0);
    CHECK(b.fps > 27 && b.fps < 31.5, "a 30 fps cap: %.1f fps", b.fps);

    // 3. The unfocused cap applies exactly when the window is not focused.
    rt.setFrameCap(0, 20);
    const Run c = empty(rt, 2.0);
    plat->windowState(st);
    if (st.focused) CHECK(c.fps > 25, "focused: the unfocused cap is not applied (%.1f fps)", c.fps);
    else            CHECK(c.fps < 22, "unfocused: its own cap is applied (%.1f fps)", c.fps);
    if (st.focused) {   // take the focus away and ask again
        SDL_Window* other = SDL_CreateWindow("other", 200, 120, 0);
        SDL_RaiseWindow(other);
        const double giveUp = wall() + 2;
        do { plat->waitEvents(0.05); plat->windowState(st); } while (st.focused && wall() < giveUp);
        if (st.focused) std::printf("  skip  the OS did not move the focus\n");
        else {
            const Run d = empty(rt, 2.0);
            CHECK(d.fps < 22 && d.fps > 15, "unfocused: its own cap is applied (%.1f fps)", d.fps);
        }
        SDL_DestroyWindow(other);
    }
    rt.setFrameCap(0);

    // 3b. Vsync off: no limit of the engine's own; a cap that does not
    // divide the refresh is used as it is.
    rt.setVsync(false);
    const Run v = empty(rt, 2.0);
    CHECK(v.fps > refresh * 1.5 && rt.frameRate() == 0, "vsync off, no cap: no limit, %.0f fps on a %.0f Hz display", v.fps, refresh);
    rt.setFrameCap(50);
    const Run v50 = empty(rt, 2.0);
    CHECK(v50.fps > 46 && v50.fps < 52 && rt.frameRate() > 49.9 && rt.frameRate() < 50.1,
          "vsync off, a 50 fps cap: %.1f fps (%.1f reported)", v50.fps, rt.frameRate());
    {   // Presenting a picture each frame, at 30: how even are the frames?
        rt.setFrameCap(30);
        rt.ctx().ecs.entity().set<Camera>({}).set<Transform>({});
        std::vector<double> ms;
        float dt = 0;
        for (int i = 0; i < 20 && rt.frameBegin(dt); ++i) { rt.tick(dt); rt.frameEnd(); }
        double last = wall();
        for (int i = 0; i < 90 && rt.frameBegin(dt); ++i) {
            rt.tick(dt); rt.frameEnd();
            const double now = wall();
            ms.push_back(1000 * (now - last)); last = now;
        }
        std::sort(ms.begin(), ms.end());
        double sum = 0; for (double m : ms) sum += m;
        const double fps = ms.empty() ? 0 : 1000.0 * (double)ms.size() / sum;
        CHECK(fps > 28 && fps < 31.5, "vsync off, a 30 fps cap, drawing: %.1f fps; p50 %.2f, p99 %.2f ms", fps,
              ms.empty() ? 0 : ms[ms.size() / 2], ms.empty() ? 0 : ms[ms.size() * 99 / 100]);
        // And no cap: the window itself must not wait for the display (the
        // renderer's "present" part reached its swap chain).
        rt.setFrameCap(0);
        for (int i = 0; i < 10 && rt.frameBegin(dt); ++i) { rt.tick(dt); rt.frameEnd(); }
        const double t0 = wall();
        int n = 0;
        while (wall() - t0 < 1.5 && rt.frameBegin(dt)) { rt.tick(dt); rt.frameEnd(); ++n; }
        const double drawnFps = n / (wall() - t0);
        CHECK(drawnFps > refresh * 1.3, "vsync off, no cap, drawing: %.0f fps on a %.0f Hz display", drawnFps,
              refresh);
        rt.ctx().ecs.delete_with<Camera>();
    }
    rt.setVsync(true);
    rt.setFrameCap(0);

    {   // 3c. Fully covered by another window: not drawn. Only where the OS
        // says so (macOS, X11, Wayland); elsewhere this is skipped.
        auto* own = (SDL_Window*)plat->backendWindowHandle();
        int x = 0, y = 0, w = 0, h = 0;
        SDL_GetWindowPosition(own, &x, &y);
        SDL_GetWindowSize(own, &w, &h);
        SDL_Window* cover = SDL_CreateWindow("cover", w + 200, h + 200, SDL_WINDOW_ALWAYS_ON_TOP | SDL_WINDOW_BORDERLESS);
        SDL_SetWindowPosition(cover, x - 100, y - 100);
        SDL_Surface* s = SDL_GetWindowSurface(cover);   // opaque pixels
        if (s) { SDL_FillSurfaceRect(s, nullptr, 0xFF202020u); SDL_UpdateWindowSurface(cover); }
        const double giveUp = wall() + 5;
        do { plat->waitEvents(0.05); plat->windowState(st); } while (!st.occluded && wall() < giveUp);
        if (!st.occluded) std::printf("  skip  the OS did not report the window as covered\n");
        else {
            CHECK(!rt.canPresent(), "covered: the frame is not drawn");
            SDL_FlushEvents(SDL_EVENT_FIRST, SDL_EVENT_LAST);
            SDL_AddEventWatch(countEvent, nullptr);
            const int ev = g_events;
            const double t0 = wall();
            int loops = 0;
            float dt = 0;
            while (wall() - t0 < 2.0 && rt.frameBegin(dt)) { rt.frameEnd(rt.canPresent()); ++loops; }
            SDL_RemoveEventWatch(countEvent, nullptr);
            CHECK(loops - (g_events - ev) <= 24, "covered, no simulation: %d frames in 2 s, %d OS event(s)", loops, g_events - ev);
            rt.startSimulation();
            const uint64_t before = rt.simulationTicks();
            const double t1 = wall();
            while (wall() - t1 < 1.0 && rt.frameBegin(dt)) { rt.tickNoRender(dt); rt.frameEnd(false); }
            const int ticks = (int)(rt.simulationTicks() - before);
            CHECK(ticks >= 50 && ticks <= 62, "covered, simulating: %d steps in 1 s", ticks);
            rt.stopSimulation();
        }
        SDL_DestroyWindow(cover);
        const double back = wall() + 5;
        do { plat->waitEvents(0.05); plat->windowState(st); } while (st.occluded && wall() < back);
        CHECK(!st.occluded && rt.canPresent(), "uncovered: drawn again");
    }

    // 4. Minimised: nothing can be presented, and nothing polls.
    auto* win = (SDL_Window*)plat->backendWindowHandle();
    SDL_MinimizeWindow(win);
    const double until = wall() + 5;
    do { plat->waitEvents(0.05); plat->windowState(st); } while (!st.unseen() && wall() < until);
    if (!st.unseen()) {
        std::printf("  skip  the OS did not minimise the window\n");
    } else {
        SDL_AddEventWatch(countEvent, nullptr);
        CHECK(!rt.canPresent(), "minimised: the frame is not drawn");
        plat->pollEvents();
        // No simulation: about ten wake-ups a second, no more. Not none:
        // work that other threads finish (an import, a job's main-thread
        // callback) is picked up by frames, and with no frames it waited until
        // the user touched the window (BUG-0121).
        SDL_FlushEvents(SDL_EVENT_FIRST, SDL_EVENT_LAST);
        std::atomic<bool> delivered{false}, finished{false};
        std::thread dog([&] {
            for (int i = 0; i < 100 && !finished; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
            if (!finished) { std::printf("  FAIL  minimised: the wait never ended (10 s)\n"); std::_Exit(1); }
        });
        std::thread worker([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            jobs::onMain([&] { delivered = true; });
        });
        const double t0 = wall(), c0 = cpu();
        const int ev0 = g_events;
        int wakes = 0;
        double deliveredAt = 0;
        while (wall() - t0 < 2.0) {
            rt.paceFrame(); ++wakes;
            jobs::pumpMain();
            if (delivered && deliveredAt == 0) deliveredAt = wall() - t0;
        }
        const double w = wall() - t0;
        finished = true;
        worker.join(); dog.join();
        CHECK(deliveredAt > 0 && deliveredAt < 1.0, "a job's main-thread callback still runs (%.2f s)", deliveredAt);
        CHECK(wakes - (g_events - ev0) <= 12 * w, "no simulation: %d wake-up(s) in %.2f s, %d OS event(s)", wakes, w, g_events - ev0);
        CHECK(100.0 * (cpu() - c0) / w < 5.0, "and %.1f %% of a core", 100.0 * (cpu() - c0) / w);

        // A simulation keeps its rate: one wake per step, about.
        rt.startSimulation();
        const uint64_t ticks0 = rt.simulationTicks();
        const double s0 = wall();
        double last = s0;
        const int ev1 = g_events;
        int loops = 0;
        while (wall() - s0 < 1.0) {
            const double now = wall();
            rt.frameHousekeeping();
            rt.tickNoRender((float)(now - last));
            last = now;
            rt.frameEnd(false);
            rt.paceFrame();
            ++loops;
        }
        const int ticks = (int)(rt.simulationTicks() - ticks0);
        CHECK(ticks >= 50 && ticks <= 62, "simulating while minimised: %d steps in 1 s", ticks);
        CHECK(loops - (g_events - ev1) <= 90, "in %d wake-ups, %d OS event(s)", loops, g_events - ev1);
        rt.stopSimulation();

        // run(), the loop the runtime offers, presents nothing while unseen;
        // its frames still run. It presented every frame (BUG-0157).
        // Last: requestClose ends run(), and the window with it.
        const uint64_t shown0 = rt.framesPresented();
        int frames = 0;
        const double r0 = wall();
        rt.run([&](float) { if (++frames >= 5 || wall() - r0 > 3.0) plat->requestClose(); });
        CHECK(frames >= 5 && rt.framesPresented() == shown0,
              "minimised, run() runs %d frame(s) and presents %d", frames, (int)(rt.framesPresented() - shown0));
    }
    rt.shutdown();
    contract.release();
    std::printf(g_bad ? "FAILED (%d)\n" : "PASSED (%d failures)\n", g_bad);
    return g_bad ? 1 : 0;
}
