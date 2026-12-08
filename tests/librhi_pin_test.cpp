// librhi_pin_test — librhi is built from source at its pinned commit, the
// library it builds is the one its header describes, and its Null backend
// makes and destroys a device, so headless tests can use it (WO-090).
//
// The pin is moved on purpose: a new librhi commit changes the ABI version,
// this test fails until the version below is changed with it, and WO-090's log
// records why. librhi's ABI is unfrozen until 1.0, so a move may break the
// renderer built on it; that is the moment to look.
#include <rhi/rhi.h>

#include <cstdio>

static_assert(RHI_ABI_VERSION_MAJOR == 0 && RHI_ABI_VERSION_MINOR == 51,
              "third_party/librhi moved: update this pin and WO-090's log together");

namespace {
int g_failures = 0;
void expect(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++g_failures;
}
}  // namespace

int main() {
    // The header compiled here and the library linked here are one build.
    expect(rhiGetAbiVersion() == RHI_ABI_VERSION, "library ABI equals header ABI (0.51)");

    // The Null backend: no GPU, never chosen automatically, always built.
    RhiDeviceDesc desc{};
    desc.struct_size = sizeof desc;
    desc.abi_version = RHI_ABI_VERSION;
    desc.backend = RHI_BACKEND_NULL;
    RhiDevice* device = nullptr;
    const RhiResult r = rhiCreateDevice(&desc, &device);
    expect(r == RHI_SUCCESS && device != nullptr, "Null backend creates a device");
    if (device) rhiDestroyDevice(device);

    // A different major is refused by name, not accepted: the guard the pin
    // relies on when a renderer is built against another librhi.
    RhiDeviceDesc wrong = desc;
    wrong.abi_version = RHI_ABI_VERSION + (1u << 16);
    RhiDevice* none = nullptr;
    expect(rhiCreateDevice(&wrong, &none) != RHI_SUCCESS && none == nullptr,
           "a device asked for another ABI major is refused");

    std::printf("%s\n", g_failures ? "librhi_pin_test: FAILED" : "librhi_pin_test: passed");
    return g_failures ? 1 : 0;
}
