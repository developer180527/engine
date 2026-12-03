// When the editor draws (WO-061), on a made-up clock.
#include "editor/core/redraw.h"
#include <cstdio>
#include <cstring>

static int g_bad = 0;
#define CHECK(c, ...) do { std::printf((c) ? "  ok    " : "  FAIL  "); std::printf(__VA_ARGS__); \
                           std::printf("\n"); if (!(c)) ++g_bad; } while (0)
using edui::Redraw;

// Frames drawn over `seconds`, looping at 120 Hz.
static int run(Redraw& r, double& t, double seconds, bool reason = false, double keepAlive = Redraw::kKeepAlive) {
    int n = 0;
    for (const double end = t + seconds; t < end; t += 1.0 / 120) {
        if (reason) r.request(t, "input");
        if (r.due(t, keepAlive)) { r.drawn(t); ++n; }
    }
    return n;
}

int main() {
    Redraw r; double t = 100;
    CHECK(r.due(t), "the first frame is drawn with no reason");
    r.drawn(t);
    int n = run(r, t, 10);
    CHECK(n >= 9 && n <= 11, "left alone for 10 s: %d frames", n);
    CHECK(!r.active(t) && !std::strcmp(r.why(), "idle"), "idle, and says so");

    n = run(r, t, 2, true);
    CHECK(n >= 239, "a reason every frame: %d frames in 2 s", n);
    CHECK(!std::strcmp(r.why(), "input"), "and the indicator names it (%s)", r.why());

    n = run(r, t, 10);
    const int settle = (int)(Redraw::kSettle * 120);
    CHECK(n >= settle - 2 && n <= settle + 12, "one settle after the last reason, then idle: %d frames", n);

    // A frame drawn for nothing must not start another settle.
    n = run(r, t, 20);
    CHECK(n <= 21, "idle frames do not keep it awake: %d frames in 20 s", n);

    n = run(r, t, 2, false, 0.25);
    CHECK(n >= 7 && n <= 9, "a blinking text cursor asks for more: %d frames in 2 s", n);

    r.continuous = true;
    n = run(r, t, 1);
    CHECK(n >= 119 && !std::strcmp(r.why(), "continuous"), "update continuously: %d frames in 1 s", n);
    r.continuous = false;
    CHECK(!r.active(t), "and off again");

    std::printf("%s\n", g_bad ? "FAILED" : "PASSED");
    return g_bad ? 1 : 0;
}
