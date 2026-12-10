// ── eng_renderer_contract_bench — a 50 000-object frame (WO-099, WO-155) ──
// Not a test: numbers. One program on the C API: a window, a camera, a sun and
// 50 000 cubes (every BENCH_MOVE_EVERY-th moving each frame, 4 by default; a
// tenth parented), drawn by forward-bgfx behind EngRendererProvider, as every
// C API game's window is:
//   build-inst/eng_renderer_contract_bench [objects] [--editor] [--budget <ms>]
// Prints the median and the 90th percentile of engStepWithDelta over 200
// frames, after 30 to warm up. The moves are made between steps and not timed.
// Needs a display; says so and exits 77 without one.
//
// --editor: the editor's frame instead of a game's, two views of the world
// (the Scene View's and the Game View's, editor-viewport surfaces at the
// window's size) handed on as the editor hands them (setHostViews).
// --budget: fails (1) when the median is past it. WO-099's budget is 4.6 ms,
// what the same frame took through IRenderer (build-inst, Apple M-series,
// 2026-12-10): behind the contract it is no slower. Only an optimised build
// is held to it; any other exits 77 (`ctest -L perf`, eng_renderer_contract_budget).
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include <eng/engine.h>

#include "capi/eng_internal.h"
#include "runtime/renderer_driver.h"
#include "runtime/runtime.h"
#include <string>

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    int objects = 50000;
    bool editor = false;
    double budget = 0;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--editor") == 0) editor = true;
        else if (std::strcmp(argv[i], "--budget") == 0 && i + 1 < argc) budget = std::atof(argv[++i]);
        else if (std::atoi(argv[i]) > 0) objects = std::atoi(argv[i]);
    }
#ifndef NDEBUG
    if (budget > 0) {
        std::printf("skip: not an optimised build, so no budget holds (run it in build-inst)\n");
        return 77;
    }
#endif

    EngEngineDesc d = ENG_INIT(EngEngineDesc);
    d.api_version = ENG_API_VERSION;
    d.app_name = "eng_renderer_contract_bench";
    EngEngine* e = nullptr;
    if (engCreateEngine(&d, &e) != ENG_OK) { std::printf("create: %s\n", engGetLastErrorMessage()); return 1; }
    EngWindowDesc wd = ENG_INIT(EngWindowDesc);
    wd.title = "eng_renderer_contract_bench";
    wd.width = 1280;
    wd.height = 720;
    EngWindow w = 0;
    if (engCreateWindow(e, &wd, &w) != ENG_OK) {
        std::printf("no window: %s\n", engGetLastErrorMessage());
        engDestroyEngine(e);
        return 77;
    }
    engSetPrimaryWindow(e, w);
    EngWorld* world = nullptr;
    if (engCreateWorld(e, nullptr, &world) != ENG_OK) { std::printf("world: %s\n", engGetLastErrorMessage()); return 1; }

    const EngComponent cT = engFindComponent(world, "core.Transform");
    const EngComponent cM = engFindComponent(world, "core.MeshRenderer");
    const EngComponent cL = engFindComponent(world, "core.Light");
    const EngComponent cC = engFindComponent(world, "core.Camera");
    uint32_t cube = 0;
    engGetPrimitiveMesh(world, ENG_PRIMITIVE_CUBE, &cube);

    // A grid on the ground, 2 m apart, seen from above and behind.
    const int side = 1;
    int across = 1;
    while (across * across < objects) ++across;
    std::vector<EngEntity> all((size_t)objects);
    std::vector<EngTransform> at((size_t)objects);
    const EngMeshRenderer mr{cube, 0};
    for (int i = 0; i < objects; ++i) {
        EngTransform t{{float(i % across) * 2.0f * side - float(across), 0.0f, -float(i / across) * 2.0f},
                       {0, 0, 0, 1}, {1, 1, 1}};
        engCreateEntity(world, nullptr, &all[(size_t)i]);
        // A tenth are children of the entity made before them: 0.5 m above it.
        if (i % 10 == 9) {
            engSetEntityParent(world, all[(size_t)i], all[(size_t)i - 1]);
            t.position = {0.0f, 1.0f, 0.0f};
            t.scale = {0.5f, 0.5f, 0.5f};
        }
        at[(size_t)i] = t;
        engAddComponent(world, all[(size_t)i], cT, &t, sizeof t);
        engAddComponent(world, all[(size_t)i], cM, &mr, sizeof mr);
    }
    EngEntity sun = 0, camera = 0;
    const EngTransform sunAt{{0, 10, 0}, {-0.383f, 0, 0, 0.924f}, {1, 1, 1}};
    engCreateEntity(world, "sun", &sun);
    engAddComponent(world, sun, cT, &sunAt, sizeof sunAt);
    engAddComponent(world, sun, cL, nullptr, 0);
    const EngTransform eye{{0, 60, 40}, {-0.38f, 0, 0, 0.925f}, {1, 1, 1}};
    engCreateEntity(world, "camera", &camera);
    engAddComponent(world, camera, cT, &eye, sizeof eye);
    engAddComponent(world, camera, cC, nullptr, 0);

    // The editor's two views, each frame, over surfaces of the window's size.
    EngineRuntime* rt = engInternalRuntime(e);
    EngSurface views[2] = {0, 0};
    if (editor) {
        engStepWithDelta(e, 1.0 / 60.0, nullptr);   // the renderer is made by now
        RendererDriver* drv = rt ? rt->rendererDriver() : nullptr;
        std::string why;
        for (EngSurface& s : views)
            if (!drv || !(s = drv->createEditorViewport(1280, 720, why))) {
                std::printf("no editor viewport: %s\n", drv ? why.c_str() : "no renderer behind the contract");
                return 1;
            }
    }
    std::vector<double> ms;
    const int frames = std::getenv("BENCH_FRAMES") ? std::atoi(std::getenv("BENCH_FRAMES")) : 230;
    const int moving = std::getenv("BENCH_STILL") ? 0 : objects;   // read once: getenv per object was most of a profile
    // Every BENCH_MOVE_EVERY-th object moves (default 4: a quarter).
    const int every = std::getenv("BENCH_MOVE_EVERY") ? std::max(1, std::atoi(std::getenv("BENCH_MOVE_EVERY"))) : 4;
    for (int frame = 0; frame < frames; ++frame) {
        // Every `every`-th top-level cube bobs (none with BENCH_STILL=1).
        for (int i = 0; i < moving; i += every) {
            if (i % 10 == 9) continue;
            EngTransform t = at[(size_t)i];
            t.position.y = 0.25f * float((frame + i) % 8);
            engSetComponent(world, all[(size_t)i], cT, &t, sizeof t);
        }
        const auto t0 = std::chrono::steady_clock::now();
        if (editor) {   // as EditorViews does each frame: both views made, then handed on
            EngRenderView v[2];
            if (!rt->primaryView(views[0], v[0]) || !rt->primaryView(views[1], v[1])) {
                std::printf("no camera view\n");
                return 1;
            }
            rt->setHostViews(v, 2);
        }
        if (engStepWithDelta(e, 1.0 / 60.0, nullptr) != ENG_OK) {
            std::printf("step: %s\n", engGetLastErrorMessage());
            return 1;
        }
        if (frame >= 30)
            ms.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    }
    std::sort(ms.begin(), ms.end());
    const double median = ms[ms.size() / 2];
    std::printf("%d objects%s: step median %.2f ms, p90 %.2f ms\n", objects, editor ? ", the editor's two views" : "",
                median, ms[ms.size() * 9 / 10]);
    if (RendererDriver* drv = editor ? rt->rendererDriver() : nullptr)
        for (EngSurface s : views) drv->destroySurface(s);
    engDestroyWorld(world);
    engDestroyEngine(e);
    if (budget > 0) {
        std::printf("%s: the median %.2f ms, the budget %.2f ms\n", median <= budget ? "within budget" : "PAST BUDGET",
                    median, budget);
        return median <= budget ? 0 : 1;
    }
    return 0;
}
