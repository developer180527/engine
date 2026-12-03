#pragma once
// Is a mouse accelerated? Move it the same distance slowly, then quickly. Raw
// counts depend only on distance, so the totals match; acceleration makes the
// quick stroke count more. Needs no native reference, so it works on every OS
// (WO-102). Hand strokes against a ruler are only good to about 10%.
#include <cmath>

namespace mouse_accel {

enum class Verdict { NotEnoughMotion, TooSimilar, Raw, Accelerated };

struct Stroke { double counts = 0; double seconds = 0; };   // net |dx|, active time

inline Verdict judge(const Stroke& slow, const Stroke& quick, double* ratio = nullptr) {
    constexpr double kMinCounts = 200;
    if (slow.counts < kMinCounts || quick.counts < kMinCounts ||
        slow.seconds <= 0 || quick.seconds <= 0)
        return Verdict::NotEnoughMotion;
    const double r = quick.counts / slow.counts;
    if (ratio) *ratio = r;
    // Strokes at one speed cannot show acceleration. Speed is distance over
    // time, and the distance is the same, so the times must differ.
    if (slow.seconds < 2.0 * quick.seconds) return Verdict::TooSimilar;
    return std::fabs(r - 1.0) <= 0.15 ? Verdict::Raw : Verdict::Accelerated;
}

} // namespace mouse_accel
