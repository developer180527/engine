// eng_renderer_contract_window_test — a game's frame through the renderer
// contract (WO-099 slice 5): a window, and the
// runtime drawing with forward-bgfx behind EngRendererProvider through
// RendererDriver, IRenderer a NullRenderer. Label `gui`: it needs a display;
// skips (77) without one.
//
//   1. the world makes it: the window surface, uploads off, the game's UI on
//      it from the start; IRenderer is the null one
//   2. the first step draws with it
//   3. steps present; forward-bgfx's stats count the camera's view, one a
//      frame, and the cube's triangles (with its mesh and without). That its
//      pixels are right is render_golden_contract's, which reads them back: a
//      window's cannot be
//   4. with no camera the frame still presents, the UI over black: no view
//      drawn and no frame dropped
//   5. a UI image is made by it; a world panel is drawn into a surface of its
//      own, read back holding its background, and goes with the panel
//   6. a resized window and the engine's end, with no error
#include <eng/engine.h>
#include <assetlib/material_asset.h>

#include "capi/eng_internal.h"
#include "render/bgfx_renderer_provider.h"
#include "runtime/renderer_driver.h"
#include "runtime/renderer_host.h"
#include "runtime/runtime.h"
#include "runtime/services/asset_service.h"
#include "runtime/ui/game_ui.h"

#include <libgui.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

static int g_bad = 0;
#define CHECK(c, ...) do { const bool ok_ = (c); std::printf(ok_ ? "  ok    " : "  FAIL  "); \
                           std::printf(__VA_ARGS__); std::printf("\n"); if (!ok_) ++g_bad; } while (0)

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("eng_renderer_contract_window_test\n");
    EngEngineDesc d = ENG_INIT(EngEngineDesc);
    d.api_version = ENG_API_VERSION;
    d.app_name = "eng_renderer_contract_window_test";
    EngEngine* e = nullptr;
    if (engCreateEngine(&d, &e) != ENG_OK) { std::printf("FAIL create: %s\n", engGetLastErrorMessage()); return 1; }
    EngWindowCapabilities caps = ENG_INIT(EngWindowCapabilities);
    engGetWindowCapabilities(e, &caps);
    if (caps.max_windows == 0) { std::printf("SKIP no display\n"); engDestroyEngine(e); return 77; }
    EngWindowDesc wd = ENG_INIT(EngWindowDesc);
    wd.title = "eng_renderer_contract_window_test";
    wd.width = 320;
    wd.height = 200;
    EngWindow w = 0;
    if (engCreateWindow(e, &wd, &w) != ENG_OK) {
        std::printf("SKIP no window: %s\n", engGetLastErrorMessage());
        engDestroyEngine(e);
        return 77;
    }
    engSetPrimaryWindow(e, w);
    EngineRuntime* rt = engInternalRuntime(e);
    EngWorld* world = nullptr;

    std::printf("0. the renderer refused: the world is, each time it is asked\n");
    {   // bgfx is one device per process: a forward-bgfx made first, over a
        // headless engine's world, is what this window's renderer cannot be.
        EngEngineDesc hd = ENG_INIT(EngEngineDesc);
        hd.api_version = ENG_API_VERSION;
        hd.app_name = "holds the device";
        EngEngine* he = nullptr;
        EngWorld* hw = nullptr;
        const bool headless = engCreateEngine(&hd, &he) == ENG_OK && engCreateWorld(he, nullptr, &hw) == ENG_OK;
        CHECK(headless, "a headless engine and its world");
        if (headless) {
            RendererHost host(RendererHost::sourcesOf(*engInternalRuntime(he)));
            RendererDriver holder;
            std::string why;
            CHECK(holder.create(engRendererForwardBgfxProvider(), hw, host, "", why), "forward-bgfx made there (%s)",
                  why.c_str());
            for (const char* time : {"first", "again"}) {
                const EngResult r = engCreateWorld(e, nullptr, &world);
                const std::string msg = r == ENG_OK ? "" : engGetLastErrorMessage();
                CHECK(r == ENG_ERROR_UNSUPPORTED && !world && msg.find("one device per process") != std::string::npos,
                      "asked %s: refused, with why (%s)", time, msg.c_str());
                if (world) { engDestroyWorld(world); world = nullptr; }
            }
            CHECK(rt->contractRendererPending() && !rt->rendererDriver(), "and the renderer still waits for one");
            holder.destroy();
        }
        if (hw) engDestroyWorld(hw);
        if (he) engDestroyEngine(he);
    }
    CHECK(engCreateWorld(e, nullptr, &world) == ENG_OK, "the device free: a world");

    std::printf("1. the world makes it\n");
    CHECK(rt->rendererBehindContract() && !rt->contractRendererPending() && rt->rendererDriver(),
          "forward-bgfx made over the world and the window");
    CHECK(!rt->assetService().uploads(), "the engine's uploads are off: the renderer draws from bytes");
    CHECK(rt->renderer().pipeline() == nullptr, "IRenderer is the null one: no pipeline of its own");
    if (!rt->rendererDriver()) {
        engDestroyEngine(e);
        std::printf("FAILED\n");
        return 1;
    }

    // A camera, a sun and a cube: the C API's components.
    const EngComponent cT = engFindComponent(world, "core.Transform");
    const EngComponent cM = engFindComponent(world, "core.MeshRenderer");
    const EngComponent cL = engFindComponent(world, "core.Light");
    const EngComponent cC = engFindComponent(world, "core.Camera");
    uint32_t cubeMesh = 0;
    engGetPrimitiveMesh(world, ENG_PRIMITIVE_CUBE, &cubeMesh);
    EngEntity cube = 0, sun = 0, camera = 0, plane = 0;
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
    engCreateEntity(world, "plane", &plane);
    engAddComponent(world, plane, cT, &at, sizeof at);

    // The game's UI, before the first step.
    EngUiFrame f = ENG_INIT(EngUiFrame);
    const EngResult ub = engUiBeginFrame(world, &f);
    const bool uiBuilt = ub == ENG_OK && engUiEndFrame(world) == ENG_OK;
    if (!uiBuilt) std::printf("  note  no UI before the first step: %d %s\n", ub, engGetLastErrorMessage());

    std::printf("2. the first step draws with it\n");
    EngStepInfo info = ENG_INIT(EngStepInfo);
    const EngResult first = engStepWithDelta(e, 1.0 / 60.0, &info);
    CHECK(first == ENG_OK, "the first step (%s)", first == ENG_OK ? "ok" : engGetLastErrorMessage());
    if (uiBuilt) CHECK(rt->gameUi() && rt->gameUi()->drawn(), "the UI made before the step is drawn by it");
    if (!rt->rendererDriver()) {
        engDestroyEngine(e);
        return 1;
    }

    std::printf("3. steps present\n");
    uint32_t presented = info.windows_presented;
    for (int i = 0; i < 10; ++i) {
        eye.position.x = 0.1f * float(i);   // a change each step: a frame is drawn, not kept
        engSetComponent(world, camera, cT, &eye, sizeof eye);
        if (uiBuilt && engUiBeginFrame(world, &f) == ENG_OK) engUiEndFrame(world);
        info = ENG_INIT(EngStepInfo);
        if (engStepWithDelta(e, 1.0 / 60.0, &info) != ENG_OK) break;
        presented += info.windows_presented;
    }
    CHECK(presented >= 5, "frames presented to the window (%u of 11)", presented);
    RendererDriver& driver = *rt->rendererDriver();
    auto* stats = static_cast<const EngRendererStats*>(driver.part(ENG_RENDERER_STATS, 1));
    EngRendererFrameStats fs{};
    fs.struct_size = sizeof fs;
    CHECK(stats && stats->get(driver.self(), &fs) == ENG_OK && fs.draws == 1,
          "forward-bgfx drew the camera's view, one a frame (%u)", fs.draws);
    CHECK(!rt->contractFrameDropped(), "no frame dropped");
    // The cube itself: the triangles the GPU was given, with it and without
    // its mesh. A few steps each, as bgfx's numbers are of a finished frame.
    const uint64_t withCube = fs.triangles;
    engRemoveComponent(world, cube, cM);
    for (int i = 0; i < 4; ++i) {
        eye.position.x = 1.0f + 0.1f * float(i);   // a change each step: drawn, not kept
        engSetComponent(world, camera, cT, &eye, sizeof eye);
        engStepWithDelta(e, 1.0 / 60.0, nullptr);
    }
    EngRendererFrameStats bare{};
    bare.struct_size = sizeof bare;
    const bool readBare = stats && stats->get(driver.self(), &bare) == ENG_OK;
    CHECK(readBare && withCube >= bare.triangles + 12, "forward-bgfx drew the cube: %llu triangles with it, %llu without",
          (unsigned long long)withCube, (unsigned long long)bare.triangles);
    engAddComponent(world, cube, cM, &mr, sizeof mr);

    std::printf("4. no camera: the UI over black\n");
    engRemoveComponent(world, camera, cC);
    uint32_t blackPresented = 0;
    bool blackStepped = true;
    for (int i = 0; i < 4; ++i) {
        if (uiBuilt && engUiBeginFrame(world, &f) == ENG_OK) engUiEndFrame(world);
        info = ENG_INIT(EngStepInfo);
        blackStepped = blackStepped && engStepWithDelta(e, 1.0 / 60.0, &info) == ENG_OK;
        blackPresented += info.windows_presented;
    }
    fs = EngRendererFrameStats{};
    fs.struct_size = sizeof fs;
    CHECK(blackStepped && blackPresented >= 2, "steps with no camera present (%u of 4)", blackPresented);
    CHECK(stats && stats->get(driver.self(), &fs) == ENG_OK && fs.draws == 0, "no view drawn (%u)", fs.draws);
    CHECK(!rt->contractFrameDropped(), "and no frame dropped: a frame of no views is one the renderer takes");
    engAddComponent(world, camera, cC, nullptr, 0);

    if (uiBuilt) {
        std::printf("5. images and panels\n");
        const unsigned char px[4] = {255, 0, 0, 255};
        EngUiImageDesc id = ENG_INIT(EngUiImageDesc);
        id.width = id.height = 1;
        id.pixels = px;
        EngUiImage image = 0;
        CHECK(engUiCreateImage(world, &id, &image) == ENG_OK && image, "a UI image, made by the renderer");
        CHECK(engUiDestroyImage(world, image) == ENG_OK, "and destroyed");
        EngUiPanelDesc pd = ENG_INIT(EngUiPanelDesc);
        pd.width = pd.height = 10;
        pd.entity = plane;
        EngUiPanel panel = 0;
        uint32_t material = 0;
        const EngResult pr = engUiCreatePanel(world, &pd, &panel, &material);
        CHECK(pr == ENG_OK && panel && material, "a world panel, with its material (%s)",
              pr == ENG_OK ? "ok" : engGetLastErrorMessage());
        const uint32_t ps = rt->gameUi() ? rt->gameUi()->panelSurface(panel) : 0;
        CHECK(ps != 0, "drawn into a surface of its own (%u)", ps);
        EngMeshRenderer onPlane{cubeMesh, material};
        engAddComponent(world, plane, cM, &onPlane, sizeof onPlane);
        // Its frame, then steps: drawn into its surface over its own background.
        EngUiFrame pf = ENG_INIT(EngUiFrame);
        const bool built = engUiBeginPanelFrame(world, panel, &pf) == ENG_OK && engUiEndPanelFrame(world, panel) == ENG_OK;
        CHECK(built, "its frame built");
        LibguiColor bg{};   // libgui's own word for its background
        libgui_frame_clear_color(static_cast<LibguiUi*>(pf.ui), &bg);
        const float expectBg[3] = {bg.r, bg.g, bg.b};
        auto* cap = static_cast<const EngRendererCapture*>(driver.part(ENG_RENDERER_CAPTURE, 1));
        std::vector<unsigned char> panelPx(size_t(20) * 20 * 4);
        bool got = false;
        for (int i = 0; i < 20 && !got; ++i) {
            eye.position.z = 5.0f + 0.01f * float(i);   // a change each step: drawn, not kept
            engSetComponent(world, camera, cT, &eye, sizeof eye);
            engStepWithDelta(e, 1.0 / 60.0, nullptr);
            uint64_t size = panelPx.size();
            got = cap && cap->read_pixels(driver.self(), ps, panelPx.data(), &size) == ENG_OK;
        }
        auto near = [](unsigned char v, float c) { return std::abs(int(v) - int(std::lround(c * 255.0f))) <= 2; };
        const unsigned char* corner = panelPx.data();
        CHECK(got && near(corner[0], expectBg[0]) && near(corner[1], expectBg[1]) && near(corner[2], expectBg[2]) &&
                  corner[3] == 255,
              "its surface holds libgui's background, opaque: %u %u %u %u", corner[0], corner[1], corner[2], corner[3]);
        CHECK(!rt->contractFrameDropped(), "no frame dropped with the panel on the plane");
        // What the renderer is served for its material: base colour named by the surface.
        std::vector<uint8_t> bytes;
        assetlib::MaterialAsset ma;
        const bool served = RendererHost::sourcesOf(*rt).materialBytes(material, bytes) &&
                            assetlib::parseMaterial(ma, bytes.data(), bytes.size());
        std::string named;
        for (const auto& t : ma.textures)
            if (t.name == "baseColor") named = t.path;
        CHECK(served && named == "engine://surface/" + std::to_string(ps), "its material's bytes name it: '%s'",
              named.c_str());
        CHECK(engUiDestroyPanel(world, panel) == ENG_OK, "the panel destroyed");
        uint64_t size = panelPx.size();
        CHECK(cap && cap->read_pixels(driver.self(), ps, panelPx.data(), &size) == ENG_ERROR_STALE_HANDLE,
              "and its surface with it");
        engRemoveComponent(world, plane, cM);
        engStepWithDelta(e, 1.0 / 60.0, nullptr);
        CHECK(!rt->contractFrameDropped(), "a step after: the material that named it is resolved again");
    }

    std::printf("6. resize and end\n");
    CHECK(engSetWindowSize(e, w, 400, 260) == ENG_OK, "the window resized");
    bool stepped = true;
    for (int i = 0; i < 5; ++i) {
        eye.position.y = 0.1f * float(i);
        engSetComponent(world, camera, cT, &eye, sizeof eye);
        stepped = stepped && engStepWithDelta(e, 1.0 / 60.0, nullptr) == ENG_OK;
    }
    CHECK(stepped, "steps after the resize");
    engDestroyWorld(world);
    engDestroyEngine(e);
    std::printf("%s\n", g_bad ? "FAILED" : "passed");
    return g_bad ? 1 : 0;
}
