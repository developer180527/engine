// ── input_ab — SDL3 mouse vs the native hid backend, same hand movement ─────
//
// THE DECISION THIS SETTLES: can SDL3 be the raw-input provider for MOUSE and
// KEYBOARD, or only for gamepads? If it measures equal to IOHIDManager, the
// Win32 Raw Input and Linux evdev backends come off the roadmap entirely
// (backlog Phase F item 26). If it doesn't, SDL3 stays window+gamepad and the
// native backends get written.
//
// WHY BOTH IN ONE PROCESS: two separate runs would compare two different hand
// movements, which is worthless at this precision. This captures both streams
// simultaneously from the same physical motion.
//
// Build (needs SDL3 for one side and IOHIDManager for the other):
//   cmake -B build-ab -DENGINE_WINDOW_BACKEND=sdl3 -DHID_BACKEND=iohid
//   cmake --build build-ab --target input_ab && ./build-ab/input_ab
//
// WHAT IT CANNOT MEASURE: true end-to-end motion-to-photon latency needs
// external hardware (a photodiode on the display, or a logic analyser on the
// mouse). This measures the INPUT STACK only — event rate, timestamp quality,
// and how long an event sits before the app can see it. That is the part where
// the two backends actually differ.
#include "hid/hid.h"
#include "cli_args.h"
#include "mouse_accel.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

struct Sample {
    uint64_t stampNs;     // the event's own timestamp (per-stream clock)
    uint64_t observedNs;  // when WE first saw it (same clock as stampNs)
    double   dx, dy;
    uint32_t device = 0;  // hid DeviceId (0 for SDL)
};

// One logical hid endpoint's contribution.
struct Endpoint {
    uint32_t id = 0, physId = 0;
    char     name[64] = {};
    size_t   motion = 0;
    double   travel = 0;
};

struct Stats {
    size_t   count       = 0;
    double   perSec      = 0;
    double   medIntervalUs = 0, p99IntervalUs = 0;
    double   medLatencyUs = 0,  p99LatencyUs  = 0;
    size_t   distinctStamps = 0;
    size_t   maxPerStamp    = 0;
    double   absTravel      = 0;   // sum |dx|+|dy|
};

double pct(std::vector<double>& v, double p) {
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    const size_t i = (size_t)std::min<double>(v.size() - 1,
                                              std::floor(p * (v.size() - 1)));
    return v[i];
}

Stats analyse(std::vector<Sample>& s, double seconds) {
    Stats st;
    st.count  = s.size();
    st.perSec = seconds > 0 ? (double)s.size() / seconds : 0.0;
    if (s.empty()) return st;

    std::sort(s.begin(), s.end(),
              [](const Sample& a, const Sample& b) { return a.stampNs < b.stampNs; });

    std::vector<double> gaps, lat;
    gaps.reserve(s.size()); lat.reserve(s.size());
    size_t run = 1, best = 1, distinct = 1;
    for (size_t i = 0; i < s.size(); ++i) {
        st.absTravel += std::fabs(s[i].dx) + std::fabs(s[i].dy);
        // Latency can only be measured within one clock; each stream uses its
        // own, which is why this is computed per-stream and never subtracted
        // across them.
        lat.push_back(s[i].observedNs >= s[i].stampNs
                      ? (double)(s[i].observedNs - s[i].stampNs) / 1000.0 : 0.0);
        if (i == 0) continue;
        const uint64_t d = s[i].stampNs - s[i - 1].stampNs;
        if (d == 0) { ++run; best = std::max(best, run); }
        else        { gaps.push_back((double)d / 1000.0); ++distinct; run = 1; }
    }
    st.distinctStamps = distinct;
    st.maxPerStamp    = std::max(best, run);
    st.medIntervalUs  = pct(gaps, 0.50);
    st.p99IntervalUs  = pct(gaps, 0.99);
    st.medLatencyUs   = pct(lat,  0.50);
    st.p99LatencyUs   = pct(lat,  0.99);
    return st;
}

void row(const char* label, const char* fmt, double a, double b) {
    char sa[64], sb[64];
    std::snprintf(sa, sizeof(sa), fmt, a);
    std::snprintf(sb, sizeof(sb), fmt, b);
    std::printf("  %-30s %14s %16s\n", label, sa, sb);
}

// `input_ab accel`: acceleration with no native reference (mouse_accel.h).
int runAccel(SDL_Window* win) {
    std::printf("\nPut the mouse against a ruler. Both strokes: the SAME distance\n"
                "(about 15 cm), straight to the right. SPACE starts and ends each.\n"
                "Move it back to the start between strokes. ESC quits. Keep the window focused.\n");
    mouse_accel::Stroke strokes[2];
    const char* names[2] = { "SLOW (about 4 seconds)", "QUICK (about half a second)" };
    for (int i = 0; i < 2; ++i) {
        std::printf("\n%s stroke: press SPACE, move, press SPACE.\n", names[i]);
        bool active = false, done = false;
        double net = 0;
        uint64_t first = 0, last = 0;
        while (!done) {
            SDL_Event e;
            while (SDL_PollEvent(&e)) {
                if (e.type == SDL_EVENT_QUIT ||
                    (e.type == SDL_EVENT_KEY_DOWN && e.key.scancode == SDL_SCANCODE_ESCAPE))
                    return 1;
                if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat &&
                    e.key.scancode == SDL_SCANCODE_SPACE) {
                    if (active) { done = true; break; }
                    active = true;
                } else if (active && e.type == SDL_EVENT_MOUSE_MOTION) {
                    net += e.motion.xrel;
                    if (!first) first = e.motion.timestamp;
                    last = e.motion.timestamp;
                }
            }
            SDL_Delay(1);
        }
        strokes[i] = { std::fabs(net), (double)(last - first) / 1e9 };
        std::printf("  %.0f counts in %.2f s\n", strokes[i].counts, strokes[i].seconds);
    }
    (void)win;
    double ratio = 0;
    switch (mouse_accel::judge(strokes[0], strokes[1], &ratio)) {
    case mouse_accel::Verdict::NotEnoughMotion: std::printf("\nNO VERDICT: too little motion.\n"); return 2;
    case mouse_accel::Verdict::TooSimilar:
        std::printf("\nNO VERDICT: the slow stroke must take at least twice as long.\n"); return 2;
    case mouse_accel::Verdict::Raw:
        std::printf("\nRAW: quick/slow = %.2f (1.00 is exact; a hand is good to about 10%%).\n", ratio); return 0;
    case mouse_accel::Verdict::Accelerated:
        std::printf("\nNOT RAW: quick/slow = %.2f. Repeat it to be sure.\n", ratio); return 3;
    }
    return 2;
}

} // namespace

int main(int argc, char** argv) {
    if (const int rc = cliCheckPositionalOnly(argc, argv, "input_ab",
            "usage: input_ab [seconds]\n"
            "       input_ab accel\n"
            "\n"
            "Captures SDL3 mouse motion and the native hid backend's from the same\n"
            "hand movement for [seconds] (default 10), then compares them.\n"
            "accel checks for mouse acceleration on any OS, by hand.\n",
            1); rc >= 0)
        return rc;
    std::setvbuf(stdout, nullptr, _IONBF, 0);   // prompts must show at once
    const bool accel = argc > 1 && std::strcmp(argv[1], "accel") == 0;
    const double seconds = argc > 1 ? std::atof(argv[1]) : 10.0;

    // Measure SDL's RAW relative deltas, not OS-accelerated ones: the whole
    // point of a raw-input path is unaccelerated counts, and the comparison
    // against IOHIDManager (which is always raw) is only meaningful this way.
    SDL_SetHint(SDL_HINT_MOUSE_RELATIVE_SYSTEM_SCALE, "0");

    if (!SDL_Init(SDL_INIT_VIDEO)) {
        std::printf("SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }
    SDL_Window* win = SDL_CreateWindow("input_ab — move the mouse in me",
                                       640, 360, SDL_WINDOW_RESIZABLE);
    if (!win) {
        std::printf("SDL_CreateWindow failed: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }
    // Relative mode: hidden, confined, delta-reporting — the state a game is in
    // during mouse-look, which is the case that matters.
    SDL_SetWindowRelativeMouseMode(win, true);
    SDL_RaiseWindow(win);

    if (accel) {
        const int rc = runAccel(win);
        SDL_SetWindowRelativeMouseMode(win, false);
        SDL_DestroyWindow(win);
        SDL_Quit();
        return rc;
    }

    hid::Context hidCtx;
    hid::Config cfg;             // mouse+keyboard+gamepad all on
    const bool hidOk = hidCtx.init(cfg);
    if (!hidOk) {
        std::printf("\n!! hid backend unavailable: %s\n", hidCtx.lastError());
        std::printf("   (on macOS this is usually Input Monitoring permission —\n"
                    "    System Settings > Privacy & Security > Input Monitoring)\n");
        std::printf("   Continuing with the SDL3 side only.\n");
    }

    // What did the native backend actually MATCH? Without this a run against a
    // device the backend does not claim looks identical to a broken backend.
    // NOTE: the backend thread enumerates asynchronously, so this is refreshed
    // whenever deviceGeneration() changes rather than sampled once here.
    size_t nPointer = 0;
    std::vector<hid::DeviceInfo> known;
    uint64_t lastGen = ~0ull;
    auto refreshDevices = [&] {
        hid::DeviceInfo devs[64];
        const size_t n = hidCtx.devices(devs, 64);
        known.assign(devs, devs + n);
        nPointer = 0;
        for (const auto& d : known)
            if (d.cls == hid::DeviceClass::Mouse) ++nPointer;
    };
    if (hidOk) {
        // Give the backend thread a moment to enumerate before judging.
        SDL_Delay(250);
        lastGen = hidCtx.deviceGeneration();
        refreshDevices();
        std::printf("\nhid matched %zu device(s):\n", known.size());
        for (const auto& d : known) {
            const char* cls = "?";
            switch (d.cls) {
                case hid::DeviceClass::Mouse:    cls = "Mouse";    break;
                case hid::DeviceClass::Keyboard: cls = "Keyboard"; break;
                case hid::DeviceClass::Gamepad:  cls = "Gamepad";  break;
                default:                         cls = "Unknown";  break;
            }
            std::printf("   [%u] %-8s %04x:%04x phys=%u  %s\n", d.id, cls,
                        d.vendorId, d.productId, d.physId, d.name);
        }
        if (nPointer == 0) {
            std::printf(
                "\n   !! NO pointer-class device matched, so the hid column will\n"
                "      read 0 and the comparison is INVALID — not a backend bug.\n"
                "      hid_iohid matches GenericDesktop Mouse/Pointer usages; a\n"
                "      MacBook TRACKPAD is a Digitizer/TouchPad (page 0x0D) and\n"
                "      does not match. Plug in a real USB/wireless mouse and use\n"
                "      THAT for the sweep.\n");
        }
    }

    std::printf("\n=== input_ab — SDL3 vs %s ===\n",
                hidOk ? "IOHIDManager (hid)" : "hid UNAVAILABLE");
    std::printf("Capturing %.0fs. KEEP THE WINDOW FOCUSED and move the mouse\n"
                "continuously in wide strokes (both stacks see the same motion).\n\n",
                seconds);

    std::vector<Sample> sdlS, hidS;
    hid::Event evts[512];
    // Every hid event type seen, so "0 motion" can be told apart from
    // "0 events" — a backend delivering buttons but no motion is a different
    // problem from one delivering nothing.
    constexpr size_t kNumEventTypes = 8;
    size_t hidTypeHist[kNumEventTypes] = {};

    const uint64_t t0Sdl = SDL_GetTicksNS();
    const uint64_t t0Hid = hid::nowNs();
    bool quit = false;
    while (!quit) {
        const uint64_t nowSdl = SDL_GetTicksNS();
        if ((double)(nowSdl - t0Sdl) / 1e9 >= seconds) break;

        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            const uint64_t obs = SDL_GetTicksNS();
            if (e.type == SDL_EVENT_MOUSE_MOTION) {
                // xrel/yrel: SDL's relative deltas. timestamp is stamped by SDL
                // at ingest with SDL_GetTicksNS (NOT a driver timestamp) — the
                // distinct-stamp metric below is what exposes what that costs.
                sdlS.push_back({ e.motion.timestamp, obs,
                                 (double)e.motion.xrel, (double)e.motion.yrel });
            } else if (e.type == SDL_EVENT_QUIT ||
                       (e.type == SDL_EVENT_KEY_DOWN &&
                        e.key.scancode == SDL_SCANCODE_ESCAPE)) {
                quit = true;
            }
        }

        if (hidOk) {
            const size_t n = hidCtx.drain(evts, 512);
            const uint64_t obs = hid::nowNs();
            for (size_t i = 0; i < n; ++i) {
                const size_t t = (size_t)evts[i].type;
                if (t < kNumEventTypes) ++hidTypeHist[t];
                if (evts[i].type == hid::EventType::MouseMotion)
                    hidS.push_back({ evts[i].timeNs, obs,
                                     (double)evts[i].value, (double)evts[i].value2,
                                     evts[i].device });
            }
        }
        if (hidOk) {
            const uint64_t g = hidCtx.deviceGeneration();
            if (g != lastGen) { lastGen = g; refreshDevices(); }
        }
        SDL_Delay(1);        // ~1kHz sampling of both queues
    }

    const double elapsed = (double)(SDL_GetTicksNS() - t0Sdl) / 1e9;
    (void)t0Hid;

    Stats a = analyse(sdlS, elapsed);
    Stats b = analyse(hidS, elapsed);

    std::printf("  %-30s %14s %16s\n", "", "SDL3", "hid (IOHID)");
    std::printf("  %s\n", std::string(62, '-').c_str());
    row("motion events",            "%.0f",  (double)a.count,        (double)b.count);
    row("events / sec",             "%.0f",  a.perSec,               b.perSec);
    row("median interval (us)",     "%.1f",  a.medIntervalUs,        b.medIntervalUs);
    row("p99 interval (us)",        "%.1f",  a.p99IntervalUs,        b.p99IntervalUs);
    row("median observe lat (us)",  "%.1f",  a.medLatencyUs,         b.medLatencyUs);
    row("p99 observe lat (us)",     "%.1f",  a.p99LatencyUs,         b.p99LatencyUs);
    row("distinct timestamps",      "%.0f",  (double)a.distinctStamps,(double)b.distinctStamps);
    row("max events sharing stamp", "%.0f",  (double)a.maxPerStamp,  (double)b.maxPerStamp);
    row("total |dx|+|dy|",          "%.0f",  a.absTravel,            b.absTravel);
    if (hidOk) {
        std::printf("  dropped (hid ring): %llu\n",
                    (unsigned long long)hidCtx.dropped());
        static const char* kNames[kNumEventTypes] = {
            "None", "MouseMotion", "Scroll", "Button",
            "Key", "Axis", "DeviceAdded", "DeviceRemoved" };
        std::printf("  hid events by type:");
        size_t total = 0;
        for (size_t i = 0; i < kNumEventTypes; ++i) {
            total += hidTypeHist[i];
            if (hidTypeHist[i]) std::printf(" %s=%zu", kNames[i], hidTypeHist[i]);
        }
        if (total == 0) std::printf(" (none at all)");
        std::printf("\n");
    }

    // ── Collapse hid endpoints by physId ───────────────────────────────────
    // One physical mouse can present several logical endpoints (one per HID
    // top-level collection), and each reports the SAME physical motion. Summing
    // all of them inflates both the event count and the travel, which makes the
    // travel comparison meaningless. Elect the busiest endpoint per physId —
    // the "one endpoint per event type" rule from hid.h.
    double hidTravelCollapsed = 0;
    size_t hidMotionCollapsed = 0;
    if (hidOk && !hidS.empty()) {
        std::vector<Endpoint> eps;
        auto findEp = [&](uint32_t id) -> Endpoint& {
            for (auto& e : eps) if (e.id == id) return e;
            Endpoint e; e.id = id;
            for (const auto& d : known)
                if (d.id == id) { e.physId = d.physId;
                                  std::snprintf(e.name, sizeof(e.name), "%s", d.name); }
            eps.push_back(e);
            return eps.back();
        };
        for (const auto& sm : hidS) {
            Endpoint& e = findEp(sm.device);
            ++e.motion;
            e.travel += std::fabs(sm.dx) + std::fabs(sm.dy);
        }
        std::printf("\n  hid motion by endpoint (physId groups the same physical device):\n");
        for (const auto& e : eps)
            std::printf("    [%u] phys=%-6u motion=%-7zu travel=%-10.0f %s\n",
                        e.id, e.physId, e.motion, e.travel, e.name);

        // Elect the busiest endpoint of each physId.
        std::vector<uint32_t> seen;
        for (const auto& e : eps) {
            bool dup = false;
            for (uint32_t p : seen) if (p == e.physId) { dup = true; break; }
            if (dup) continue;
            const Endpoint* best = &e;
            for (const auto& o : eps)
                if (o.physId == e.physId && o.motion > best->motion) best = &o;
            seen.push_back(e.physId);
            hidMotionCollapsed += best->motion;
            hidTravelCollapsed += best->travel;
        }
        std::printf("    -> collapsed to %zu physical device(s): motion=%zu travel=%.0f\n",
                    seen.size(), hidMotionCollapsed, hidTravelCollapsed);
    }

    // ── Verdict ────────────────────────────────────────────────────────────
    std::printf("\n  Interpretation\n");
    if (a.count == 0) {
        std::printf("  * NO SDL motion captured — was the window focused?\n");
    } else {
        const double stampRatio = (double)a.distinctStamps / (double)a.count;
        std::printf("  * SDL distinct-stamp ratio %.2f, max %zu events share one\n"
                    "    timestamp. Near 1.00 => usable for sub-tick input;\n"
                    "    well below => SDL batches stamps and sub-tick ordering\n"
                    "    inside a batch is lost.\n", stampRatio, a.maxPerStamp);
        if (b.count == 0 && hidOk && nPointer == 0) {
            std::printf("  * hid matched no pointer device, so NO comparison is\n"
                        "    possible from this run — see the warning above.\n");
        }
        if (b.count > 0) {
            // hid splits one hardware report into several element events (X, Y
            // separately), so its raw event count is NOT the report rate. Its
            // DISTINCT TIMESTAMP count is: one stamp per report.
            std::printf("  * hid emits %.2f events per distinct timestamp (element\n"
                        "    splitting + endpoints); its %zu distinct stamps are the\n"
                        "    real hardware report count.\n",
                        (double)b.count / std::max<size_t>(1, b.distinctStamps),
                        b.distinctStamps);
            std::printf("  * REPORT ratio SDL/hid %.3f (SDL events vs hid distinct\n"
                        "    stamps). ~1.0 means SDL sees every hardware report and is\n"
                        "    NOT coalescing.\n",
                        (double)a.count / std::max<size_t>(1, b.distinctStamps));
            if (hidTravelCollapsed > 0)
                std::printf("  * travel ratio SDL/hid %.3f (endpoint-collapsed). ~1.0 =>\n"
                            "    SDL gives raw counts like IOHID; a stable other constant\n"
                            "    => scaled/accelerated, and aim feel would not match.\n",
                            a.absTravel / hidTravelCollapsed);
        }
    }
    std::printf("\n  Reminder: end-to-end motion-to-photon needs external\n"
                "  hardware. This is the input stack only.\n\n");

    hidCtx.shutdown();
    SDL_SetWindowRelativeMouseMode(win, false);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}
