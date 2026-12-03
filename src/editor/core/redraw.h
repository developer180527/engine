#pragma once
// ── Redraw — when the editor draws a frame (WO-061) ──────────────────────────
// The editor draws for a reason (input, loading, a playing animation, ...) and
// goes on drawing for a moment after the last one, so hover delays, fades and
// multi-frame layout settle. With no reason it draws a frame now and then, so a
// change nobody reported still appears.
//
// Seconds are the caller's clock; there is none here, so tests need not wait.
#include <cstdint>

namespace edui {

class Redraw {
public:
    // Longer than ImGui's hover delay (0.15 s still, then 0.40 s).
    static constexpr double kSettle = 0.75;
    static constexpr double kKeepAlive = 1.0;

    bool continuous = false;   // "update continuously": every frame, for debugging

    // Something changed. `why` is a literal, shown by the indicator.
    void request(double now, const char* why) {
        m_until = now + kSettle;
        m_why = why;
    }
    // With a reason in force the loop runs at its full rate.
    bool active(double now) const { return continuous || now < m_until; }
    // Whether to draw now. keepAlive: seconds between frames with no reason.
    bool due(double now, double keepAlive = kKeepAlive) const {
        return active(now) || m_frames == 0 || now - m_drawn >= keepAlive;
    }
    void drawn(double now) {
        m_shown = continuous ? "continuous" : now < m_until ? m_why : "idle";
        m_drawn = now;
        ++m_frames;
    }

    uint64_t    frames() const { return m_frames; }
    const char* why() const { return m_shown; }   // why the last frame was drawn

private:
    double      m_until = -1.0, m_drawn = 0.0;
    const char* m_why = "start";
    const char* m_shown = "start";
    uint64_t    m_frames = 0;
};

}  // namespace edui
