// ── platform_factory — the platform this build has ──────────────────────────
// The ONE place that names a windowing backend class. Apps call
// makeDefaultPlatform(). SDL3 is the window backend.
#include "runtime/platform/platform.h"

// A server build has no windowing library at all, and on Linux that is the
// difference between a binary that starts on a headless box and one that
// fails to load libX11. So the other choice here is "no window system", and
// like the renderer's factory in runtime_boot.cpp this is where the
// build-time decision belongs: one #if, at the point of the choice.
#if ENGINE_SERVER_BUILD
    #include "runtime/platform/headless_platform.h"
#else
    #include "runtime/platform/sdl3_platform.h"
#endif

std::unique_ptr<IPlatform> makeDefaultPlatform() {
#if ENGINE_SERVER_BUILD
    return std::make_unique<HeadlessPlatform>();
#else
    return std::make_unique<Sdl3Platform>();
#endif
}

const char* windowBackendName() {
#if ENGINE_SERVER_BUILD
    return "headless";
#else
    return "sdl3";
#endif
}
