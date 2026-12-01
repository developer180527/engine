// rhi.cpp — the library side of include/rhi/rhi.h.
//
// C++ inside, C at the boundary: the backends will be C++ (and Objective-C++
// for Metal), and nothing of that may show through the header.
#include "rhi/rhi.h"

#include <cstddef>

namespace {

// The backends this build compiled, in fallback order (design-api.md §4.7).
// None until G2 adds the first; each backend's CMake option appends itself
// here through a definition, never by an #ifdef on the OS.
constexpr rhi_backend kBuilt[] = {
    RHI_BACKEND_NONE,   // a placeholder so the array is never empty; not counted
};
constexpr uint32_t kBuiltCount = 0;
static_assert(kBuiltCount <= sizeof kBuilt / sizeof kBuilt[0], "kBuiltCount counts entries of kBuilt");

}  // namespace

extern "C" {

uint32_t rhi_version(void) { return RHI_VERSION; }

const char* rhi_backend_name(rhi_backend backend) {
    switch (backend) {
        case RHI_BACKEND_NONE:   return "none";
        case RHI_BACKEND_METAL:  return "metal";
        case RHI_BACKEND_VULKAN: return "vulkan";
    }
    return nullptr;
}

uint32_t rhi_backends_built(rhi_backend* out, uint32_t capacity) {
    for (uint32_t i = 0; out && i < kBuiltCount && i < capacity; ++i) out[i] = kBuilt[i];
    return kBuiltCount;
}

}  // extern "C"
