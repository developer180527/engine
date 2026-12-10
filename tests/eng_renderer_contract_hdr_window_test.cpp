// eng_renderer_contract_hdr_window_test — an HDR window behind the renderer
// contract (WO-099, contract 6): ENGINE_RENDERER_CONTRACT=1, a window asked
// for with ENG_WINDOW_HDR_IF_AVAILABLE, forward-bgfx behind
// EngRendererProvider. Label `gui`: it needs a display; skips (77) without.
//
//   1. the first step makes the window surface HDR when this display shows
//      extended range, and SDR, said by name, when it does not: never an
//      error, never a window without a surface
//   2. made HDR: the layer the window shows is what was asked (EDR on,
//      extended linear sRGB, RGBA16F), observed, not assumed
//   3. frames present with the headroom passed each frame; none dropped
//   4. a resize keeps it HDR
// Its pixels cannot be read from a window; the output pass's extended-linear
// encoding is the IRenderer path's own, tested there.
#include <eng/engine.h>

#include "capi/eng_internal.h"
#include "runtime/platform/platform.h"
#include "runtime/renderer_driver.h"
#include "runtime/runtime.h"

#include <cstdio>
#include <cstdlib>
#include <string>

static int g_bad = 0;
#define CHECK(c, ...) do { const bool ok_ = (c); std::printf(ok_ ? "  ok    " : "  FAIL  "); \
                           std::printf(__VA_ARGS__); std::printf("\n"); if (!ok_) ++g_bad; } while (0)

static bool has(const std::string& s, const char* what) { return s.find(what) != std::string::npos; }

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("eng_renderer_contract_hdr_window_test\n");
    setenv("ENGINE_RENDERER_CONTRACT", "1", 1);
    EngEngineDesc d = ENG_INIT(EngEngineDesc);
    d.api_version = ENG_API_VERSION;
    d.app_name = "eng_renderer_contract_hdr_window_test";
    EngEngine* e = nullptr;
    if (engCreateEngine(&d, &e) != ENG_OK) { std::printf("FAIL create: %s\n", engGetLastErrorMessage()); return 1; }
    EngWindowCapabilities caps = ENG_INIT(EngWindowCapabilities);
    engGetWindowCapabilities(e, &caps);
    if (caps.max_windows == 0) { std::printf("SKIP no display\n"); engDestroyEngine(e); return 77; }
    EngWindowDesc wd = ENG_INIT(EngWindowDesc);
    wd.title = "eng_renderer_contract_hdr_window_test";
    wd.width = 320;
    wd.height = 200;
    wd.flags = ENG_WINDOW_HDR_IF_AVAILABLE;
    EngWindow w = 0;
    if (engCreateWindow(e, &wd, &w) != ENG_OK) {
        std::printf("SKIP no window: %s\n", engGetLastErrorMessage());
        engDestroyEngine(e);
        return 77;
    }
    engSetPrimaryWindow(e, w);
    EngineRuntime* rt = engInternalRuntime(e);
    EngWorld* world = nullptr;
    CHECK(engCreateWorld(e, nullptr, &world) == ENG_OK, "a world");
    const EngComponent cT = engFindComponent(world, "core.Transform");
    const EngComponent cC = engFindComponent(world, "core.Camera");
    const EngComponent cM = engFindComponent(world, "core.MeshRenderer");
    const EngComponent cL = engFindComponent(world, "core.Light");
    uint32_t cubeMesh = 0;
    engGetPrimitiveMesh(world, ENG_PRIMITIVE_CUBE, &cubeMesh);
    EngEntity cube = 0, sun = 0, camera = 0;
    EngTransform at{{0, 0, 0}, {0, 0, 0, 1}, {1, 1, 1}};
    engCreateEntity(world, "cube", &cube);
    engAddComponent(world, cube, cT, &at, sizeof at);
    EngMeshRenderer mr{cubeMesh, 0};
    engAddComponent(world, cube, cM, &mr, sizeof mr);
    engCreateEntity(world, "sun", &sun);
    engAddComponent(world, sun, cT, &at, sizeof at);
    engAddComponent(world, sun, cL, nullptr, 0);
    EngTransform eye{{0, 0, 5}, {0, 0, 0, 1}, {1, 1, 1}};
    engCreateEntity(world, "camera", &camera);
    engAddComponent(world, camera, cT, &eye, sizeof eye);
    engAddComponent(world, camera, cC, nullptr, 0);

    std::printf("1. the first step makes the window surface\n");
    EngStepInfo info = ENG_INIT(EngStepInfo);
    const EngResult first = engStepWithDelta(e, 1.0 / 60.0, &info);
    CHECK(first == ENG_OK, "the first step (%s)", first == ENG_OK ? "ok" : engGetLastErrorMessage());
    CHECK(rt->rendererDriver() && rt->rendererDriver()->live(), "forward-bgfx made, with a window surface");
    if (!rt->rendererDriver()) {
        engDestroyEngine(e);
        return 1;
    }
    const bool hdr = rt->hdrOutputActive();
    std::printf("  note  this display: %s\n", hdr ? "HDR" : "SDR (the renderer said why, in the log above)");

    auto steps = [&](int n, float dx) {
        uint32_t presented = 0;
        for (int i = 0; i < n; ++i) {
            eye.position.x = dx + 0.05f * float(i);   // a change each step: a frame is drawn, not kept
            engSetComponent(world, camera, cT, &eye, sizeof eye);
            info = ENG_INIT(EngStepInfo);
            if (engStepWithDelta(e, 1.0 / 60.0, &info) != ENG_OK) break;
            presented += info.windows_presented;
        }
        return presented;
    };
    std::printf("2. the layer the window shows\n");
    const uint32_t presented = steps(8, 0.0f);
    const std::string layer = rt->platform().hdrSurfaceDescription();
    std::printf("  note  %s\n", layer.c_str());
    if (hdr) {
#if defined(__APPLE__)
        CHECK(has(layer, "edr=YES") && has(layer, "ExtendedLinearSRGB") && has(layer, "pixelFormat=115"),
              "EDR on, extended linear sRGB, RGBA16Float (115): %s", layer.c_str());
#endif
    } else {
#if defined(__APPLE__)
        CHECK(!has(layer, "pixelFormat=115"), "SDR: not an RGBA16Float layer (%s)", layer.c_str());
#endif
    }

    std::printf("3. frames present\n");
    CHECK(presented >= 5, "frames presented to the window (%u of 8)", presented);
    CHECK(!rt->contractFrameDropped(), "no frame dropped (the headroom passed each frame is taken)");

    std::printf("4. a resize keeps it\n");
    CHECK(engSetWindowSize(e, w, 400, 260) == ENG_OK, "the window resized");
    const uint32_t after = steps(8, 1.0f);
    CHECK(after >= 3 && !rt->contractFrameDropped(), "frames after the resize (%u of 8), none dropped", after);
    const std::string resized = rt->platform().hdrSurfaceDescription();
#if defined(__APPLE__)
    if (hdr)
        CHECK(has(resized, "edr=YES") && has(resized, "pixelFormat=115"), "still HDR after the resize: %s",
              resized.c_str());
#endif
    CHECK(rt->hdrOutputActive() == hdr, "and the engine still says so");
    engDestroyWorld(world);
    engDestroyEngine(e);
    std::printf("%s\n", g_bad ? "FAILED" : "passed");
    return g_bad ? 1 : 0;
}
