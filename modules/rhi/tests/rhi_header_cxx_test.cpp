// rhi_header_cxx_test — include/rhi/rhi.h from C++.
//
// The header is C, and C++ consumers (the engine first) must get it with C
// linkage and the same values, warning-free at -Wall -Wextra -Wpedantic.
#include <rhi/rhi.h>

#include <cstdio>
#include <cstring>
#include <type_traits>

// Values are ABI: a consumer compiled against 0.1 passes these numbers.
static_assert(RHI_BACKEND_NONE == 0 && RHI_BACKEND_METAL == 1 && RHI_BACKEND_VULKAN == 2,
              "backend values are part of the ABI");
static_assert(std::is_same_v<decltype(&rhi_version), uint32_t (*)()>, "rhi_version's signature");
static_assert(std::is_same_v<decltype(&rhi_backends_built), uint32_t (*)(rhi_backend*, uint32_t)>,
              "rhi_backends_built's signature");

// C linkage, checked by the linker: this declaration has C++ linkage unless
// the header's extern "C" applies, and then it would not link.
extern "C" uint32_t rhi_version(void);

int main() {
    const bool ok = rhi_version() == RHI_VERSION && std::strcmp(rhi_backend_name(RHI_BACKEND_METAL), "metal") == 0;
    std::printf("rhi_header_cxx_test: %s\n", ok ? "ok" : "FAIL");
    return ok ? 0 : 1;
}
