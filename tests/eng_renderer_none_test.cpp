// eng_renderer_none_test — a headless engine's frame behind the renderer
// contract (WO-099 slice 11): `none` is engRendererNoneProvider through
// RendererDriver, made with the world as forward-bgfx is with a window; each
// step hands it one frame, an empty packet, which it keeps every rule for.
// Headless: runs everywhere.
#include <eng/engine.h>

#include "capi/eng_internal.h"
#include "render/null_renderer_provider.h"
#include "runtime/renderer_driver.h"
#include "runtime/runtime.h"

#include <cstdio>

static int g_bad = 0;
#define CHECK(c, ...) do { const bool ok_ = (c); std::printf(ok_ ? "  ok    " : "  FAIL  "); \
                           std::printf(__VA_ARGS__); std::printf("\n"); if (!ok_) ++g_bad; } while (0)

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("eng_renderer_none_test\n");
    EngEngineDesc d = ENG_INIT(EngEngineDesc);
    d.api_version = ENG_API_VERSION;
    d.app_name = "eng_renderer_none_test";
    EngEngine* e = nullptr;
    if (engCreateEngine(&d, &e) != ENG_OK) { std::printf("FAIL create: %s\n", engGetLastErrorMessage()); return 1; }

    std::printf("1. before a world: waiting, nothing handed on\n");
    CHECK(engStepWithDelta(e, 1.0 / 60, nullptr) == ENG_OK, "a step with no world");
    EngineRuntime* rt = engInternalRuntime(e);
    CHECK(rt && rt->contractRendererPending() && !rt->rendererDriver() && rt->contractFrames() == 0,
          "`none` waits for the world it is made with");

    std::printf("2. the world makes it\n");
    EngWorld* world = nullptr;
    CHECK(engCreateWorld(e, nullptr, &world) == ENG_OK, "a world (%s)", engGetLastErrorMessage());
    CHECK(rt->rendererBehindContract() && !rt->contractRendererPending() && rt->rendererDriver() &&
              rt->rendererDriver()->provider() == engRendererNoneProvider(),
          "engRendererNoneProvider made over it");

    std::printf("3. each step hands it a frame, which it takes\n");
    EngStepInfo si = ENG_INIT(EngStepInfo);
    for (int i = 0; i < 3; ++i) engStepWithDelta(e, 1.0 / 60, &si);
    CHECK(rt->contractFrames() == 3 && !rt->contractFrameDropped(), "three steps, three frames (%llu), none refused",
          (unsigned long long)rt->contractFrames());
    CHECK(si.windows_presented == 0, "and nothing presented");

    std::printf("4. a second world: the renderer is the first's, still taking frames\n");
    engDestroyWorld(world);
    world = nullptr;
    CHECK(engCreateWorld(e, nullptr, &world) == ENG_OK, "another world");
    engStepWithDelta(e, 1.0 / 60, nullptr);
    CHECK(rt->contractFrames() == 4 && !rt->contractFrameDropped(), "its step hands a frame too");

    engDestroyWorld(world);
    engDestroyEngine(e);
    std::printf(g_bad ? "FAILED\n" : "passed\n");
    return g_bad ? 1 : 0;
}
