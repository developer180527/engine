#pragma once
// ── device_heap.h — what the GPU library holds on the CPU heap (WO-062) ─────
//
// Every byte bgfx and bx allocate goes through the engine's allocator
// (renderer/device.cpp), which counts it here as well as tagging it Rendering.
// The Rendering tag also holds the renderer's own vectors and caches; these two
// numbers are bgfx alone, which is what a host's device settings decide.
//
// Read by the windowed budget check (tests/device_heap_budget_test.cpp) and
// logged at renderer shutdown. Zero in a process that never started bgfx.
#include <cstdint>

namespace rdev {
int64_t deviceHeapLive();   // bytes bgfx holds now
int64_t deviceHeapPeak();   // the most it has held since the process started
} // namespace rdev
