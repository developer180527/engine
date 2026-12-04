#pragma once
// ── FramePacer — the engine's frame limiter (WO-061) ─────────────────────────
// The display (vsync) sets the timing whenever it blocks. This holds the rate
// when it does not: a covered window, vsync off, nothing presented.
//
// It keeps a running target time, advanced by one period a frame, and sleeps
// only the remainder. The target is kept within one period of now, so a stall
// is not followed by a burst of catch-up frames. The limit is set slightly
// above the refresh rate, so the sleep never competes with a vsync that works.
//
// The arithmetic is here, without a clock, so it can be tested without waiting.
#include <algorithm>
#include <cmath>
#include <cstdint>

class FramePacer {
public:
    static constexpr int    kFallbackMilliHz = 60000;  // the display did not say
    static constexpr double kHeadroom = 1.02;          // faster than the refresh
    static constexpr double kMinCapFps = 1.0;          // slower caps become this
    static constexpr double kSameRate = 0.002;         // 0.2 %: the same rate

    // refreshMilliHz 0 or less: unknown, so 60 Hz. capFps 0 or less: no cap.
    // A cap below the refresh is rounded DOWN to the refresh divided by a whole
    // number (a cap within kSameRate below such a rate is that rate), because any other rate shows frames for uneven times (a 50 fps
    // cap on 120 Hz is 40). With vsync off any cap is allowed, and the cap
    // alone decides, and with no cap there is no limit. Returns the rate in use,
    // in fps; 0: no limit.
    double setRate(int refreshMilliHz, double capFps, bool vsync = true) {
        const double refresh =
            (refreshMilliHz > 0 ? refreshMilliHz : kFallbackMilliHz) / 1000.0;
        // No vsync and no cap: as fast as the machine goes. The engine picks no
        // rate of its own; a developer who wants one sets a cap.
        if (!vsync && capFps <= 0) { m_periodNs = 0; return m_rate = 0; }
        double rate = refresh, limit = refresh * kHeadroom;
        // At least 1 fps: a cap of 0.0001 slept 10,000 s a frame (a hung game),
        // and 1e-300 made the period infinite, an undefined conversion to
        // int64. project.json's maxFps is anyone's typo.
        if (capFps > 0 && capFps < kMinCapFps) capFps = kMinCapFps;
        if (capFps > 0 && (capFps < refresh || !vsync)) {
            // Displays do not sit on round numbers: 60 Hz ones report 59.94 to
            // 60.05, 144 Hz ones 144.05. A cap within kSameRate of a rate the
            // display can show is that rate, or a 60 cap on a 60.02 Hz display
            // ran at 30 (BUG-0120). Caps further below still round down: 143 on
            // 144 Hz is 72 (BUG-0115).
            const double every = std::ceil(refresh / capFps * (1.0 - kSameRate));
            if (!vsync)          rate = limit = capFps;
            else if (every > 1)  rate = limit = refresh / every;   // no headroom
            // every == 1: the refresh itself, and vsync holds that (DR-0040).
        }
        m_periodNs = (int64_t)(1e9 / limit);
        return m_rate = rate;
    }
    void   setRefresh(int milliHz) { setRate(milliHz, 0); }
    double rate() const { return m_rate; }
    int64_t periodNs() const { return m_periodNs; }

    // The time, in the caller's clock, to sleep until before the next frame;
    // `now` or earlier means do not sleep.
    int64_t next(int64_t nowNs) {
        if (m_periodNs <= 0) return nowNs;   // no limit
        if (!m_started) { m_started = true; m_target = nowNs; return nowNs; }
        m_target += m_periodNs;
        m_target = std::clamp(m_target, nowNs - m_periodNs, nowNs + m_periodNs);
        return m_target;
    }
    void reset() { m_started = false; }

private:
    int64_t m_periodNs = (int64_t)(1e12 / (kFallbackMilliHz * kHeadroom));
    int64_t m_target   = 0;
    double  m_rate     = 60.0;
    bool    m_started  = false;
};

// Sleeps until steady_clock reaches `untilNs`, on an OS timer (never a spin).
void sleepUntilNs(int64_t untilNs);
int64_t steadyNowNs();
