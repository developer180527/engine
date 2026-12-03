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

    // refreshMilliHz 0 or less: unknown, so 60 Hz. capFps 0 or less: no cap.
    // A cap below the refresh is rounded DOWN to the refresh divided by a whole
    // number, because any other rate shows frames for uneven times (a 50 fps
    // cap on 120 Hz is 40). With vsync off any cap is allowed, and the cap
    // alone decides. Returns the rate in use, in fps.
    double setRate(int refreshMilliHz, double capFps, bool vsync = true) {
        const double refresh =
            (refreshMilliHz > 0 ? refreshMilliHz : kFallbackMilliHz) / 1000.0;
        double rate = refresh, limit = refresh * kHeadroom;
        // At least 1 fps: a cap of 0.0001 slept 10,000 s a frame (a hung game),
        // and 1e-300 made the period infinite, an undefined conversion to
        // int64. project.json's maxFps is anyone's typo.
        if (capFps > 0 && capFps < kMinCapFps) capFps = kMinCapFps;
        if (capFps > 0 && (capFps < refresh || !vsync)) {
            // 1e-4: a display that reports a hair above its nominal rate
            // (60.001 Hz, cap 60) keeps the full rate. It was 0.01, which also
            // ignored real caps within 1 % of the refresh: 143 on 144 Hz ran at
            // 144 (BUG-0115).
            rate = vsync ? refresh / std::ceil(refresh / capFps - 1e-4) : capFps;
            limit = rate;   // no headroom: a cap is never exceeded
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
