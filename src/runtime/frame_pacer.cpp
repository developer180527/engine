#include "runtime/frame_pacer.h"

#include "core/os/os_system.h"

#include <chrono>

int64_t steadyNowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

// os::sleepFor is as fine as the OS allows: Windows's default sleep is 15.6 ms
// coarse, too coarse for a frame.
void sleepUntilNs(int64_t untilNs) {
    const int64_t left = untilNs - steadyNowNs();
    if (left > 0) engine::os::sleepFor(left);
}
