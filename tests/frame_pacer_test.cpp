// The frame limiter's arithmetic, on a made-up clock, and one real sleep (WO-061).
#include "runtime/frame_pacer.h"
#include <cstdio>

static int g_bad = 0;
#define CHECK(c, ...) do { std::printf((c) ? "  ok    " : "  FAIL  "); std::printf(__VA_ARGS__); \
                           std::printf("\n"); if (!(c)) ++g_bad; } while (0)
constexpr int64_t kMs = 1000000;

int main() {
    {   // Nothing else blocks: the limiter alone holds the rate.
        FramePacer p; p.setRefresh(120000);
        int64_t now = 0; int frames = 0;
        while (now < 1000 * kMs) {
            const int64_t t = p.next(now);
            if (t > now) now = t;
            now += 30000;   // 0.03 ms of work
            ++frames;
        }
        CHECK(frames >= 118 && frames <= 126, "120 Hz, nothing blocks: %d frames in 1 s", frames);
    }
    {   // Vsync works: the limiter must not sleep.
        FramePacer p; p.setRefresh(120000);
        int64_t now = 0, slept = 0;
        for (int i = 0; i < 1000; ++i) {
            const int64_t t = p.next(now);
            if (t > now) { slept += t - now; now = t; }
            now += 1000000000 / 120;
        }
        CHECK(slept == 0, "120 Hz vsync blocks: the limiter slept %lld ns", (long long)slept);
    }
    {   // A stall is not followed by a burst.
        FramePacer p; p.setRefresh(60000);
        int64_t now = 0;
        for (int i = 0; i < 10; ++i) { const int64_t t = p.next(now); if (t > now) now = t; }
        now += 500 * kMs;
        int burst = 0;
        for (int i = 0; i < 10; ++i) { const int64_t t = p.next(now); if (t <= now) ++burst; else now = t; }
        CHECK(burst <= 2, "after a 500 ms stall: %d frame(s) without a wait", burst);
    }
    {   // An unknown refresh rate is 60 Hz.
        FramePacer p; p.setRefresh(0);
        FramePacer q; q.setRefresh(60000);
        CHECK(p.periodNs() == q.periodNs(), "unknown refresh is 60 Hz");
    }
    {   // Vsync off and no cap: no limit, and a cap afterwards works again.
        FramePacer p;
        CHECK(p.setRate(120000, 0, false) == 0 && p.next(5 * kMs) == 5 * kMs && p.next(5 * kMs) == 5 * kMs,
              "vsync off, no cap: never sleeps");
        p.setRate(120000, 30, false);
        int64_t now = 5 * kMs, n = 0;
        while (now < 1005 * kMs) { const int64_t t = p.next(now); if (t > now) now = t; now += 1000; ++n; }
        CHECK(n >= 29 && n <= 32, "then a 30 cap: %lld frames in 1 s", (long long)n);
    }
    {   // Caps divide the refresh; with vsync off they do not have to.
        FramePacer p;
        auto is = [&](int mhz, double cap, bool vs, double want) {
            const double got = p.setRate(mhz, cap, vs);
            CHECK(got > want - 0.01 && got < want + 0.01, "%.3f Hz, cap %.2f%s: %.3f fps",
                  mhz / 1000.0, cap, vs ? "" : ", vsync off", got);
        };
        is(120000, 60, true, 60);  is(120000, 50, true, 40);  is(120000, 30, true, 30);
        is(120000, 200, true, 120); is(120000, 0, true, 120); is(60000, 59, true, 30);
        is(59940, 59.94, true, 59.94); is(59940, 60, true, 59.94);
        // A cap just under the refresh is rounded down too, not ignored: 143 on
        // 144 Hz is 72, not 144. Only a display reporting a hair above its
        // nominal rate (60.001 Hz, cap 60) keeps the full rate.
        is(144000, 143, true, 72); is(120000, 119, true, 60); is(60000, 59.5, true, 30);
        // Displays do not sit on round numbers: these are rates real monitors
        // report. A cap at the nominal rate must not halve them (BUG-0120).
        is(60020, 60, true, 60.02); is(60050, 60, true, 60.05); is(75025, 75, true, 75.025);
        is(144050, 144, true, 144.05); is(165020, 165, true, 165.02); is(60000, 59.94, true, 60);
        is(144050, 72, true, 72.025); is(60020, 30, true, 30.01); is(120060, 30, true, 30.015);
        is(360000, 359, true, 180);   // one below a fast display is still a real cap
        is(60001, 60, true, 60.001); is(59941, 59.94, true, 59.941);
        {   // A cap that means the refresh itself leaves the pacing to vsync.
            FramePacer none; none.setRate(60020, 0);
            p.setRate(60020, 60);
            CHECK(p.periodNs() == none.periodNs(), "60.02 Hz, cap 60 is paced as no cap is");
        }
        is(120000, 50, false, 50); is(120000, 200, false, 200);
        // A cap under 1 fps is 1 fps: 0.0001 slept 10,000 s a frame, and 1e-300
        // made the period infinite (UBSan: inf converted to int64).
        is(60000, 0.0001, true, 1); is(60000, 1e-300, true, 1); is(60000, 5e-324, false, 1);
        p.setRate(60000, 1e-300);
        CHECK(p.periodNs() == 1000 * kMs, "a 1e-300 cap: one frame a second (%lld ns)", (long long)p.periodNs());
        p.setRate(120000, 30);
        int64_t now = 0; int frames = 0;
        while (now < 1000 * kMs) { const int64_t t = p.next(now); if (t > now) now = t; now += 30000; ++frames; }
        CHECK(frames >= 29 && frames <= 31, "a 30 fps cap: %d frames in 1 s", frames);
    }
    {   // The OS sleep wakes late by little, and never early.
        const int64_t t = steadyNowNs() + 8 * kMs;
        sleepUntilNs(t);
        const int64_t late = steadyNowNs() - t;
        CHECK(late >= -1 * kMs && late < 100 * kMs, "an 8 ms sleep: %lld us late", (long long)(late / 1000));
        const int64_t a = steadyNowNs();
        sleepUntilNs(a - 1);
        CHECK(steadyNowNs() - a < 50 * kMs, "a time in the past does not sleep");
    }
    std::printf(g_bad ? "FAILED (%d)\n" : "PASSED (%d failures)\n", g_bad);
    return g_bad ? 1 : 0;
}
