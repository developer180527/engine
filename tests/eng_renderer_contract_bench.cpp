// ── eng_renderer_contract_bench — a 50 000-object frame, both ways (WO-099) ──
// Not a test: numbers. One program on the C API: a window, a camera, a sun and
// 50 000 cubes (a quarter moving every frame, a tenth parented), stepped with
// the renderer the engine has today (IRenderer) or with forward-bgfx behind
// the contract (ENGINE_RENDERER_CONTRACT=1), each in its own process:
//   build-inst/eng_renderer_contract_bench            the IRenderer path
//   build-inst/eng_renderer_contract_bench contract   behind the contract
// Prints the median and the 90th percentile of engStepWithDelta over 200
// frames, after 30 to warm up. The moves are made between steps and not timed.
// Needs a display; says so and exits 77 without one.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include <eng/engine.h>

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const bool contract = argc > 1 && std::strcmp(argv[1], "contract") == 0;
    const int objects = argc > 2 ? std::atoi(argv[2]) : 50000;
    if (contract) setenv("ENGINE_RENDERER_CONTRACT", "1", 1);
    else unsetenv("ENGINE_RENDERER_CONTRACT");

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
        if (engStepWithDelta(e, 1.0 / 60.0, nullptr) != ENG_OK) {
            std::printf("step: %s\n", engGetLastErrorMessage());
            return 1;
        }
        if (frame >= 30)
            ms.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    }
    std::sort(ms.begin(), ms.end());
    std::printf("%s, %d objects: step median %.2f ms, p90 %.2f ms\n", contract ? "contract " : "IRenderer",
                objects, ms[ms.size() / 2], ms[ms.size() * 9 / 10]);
    engDestroyWorld(world);
    engDestroyEngine(e);
    return 0;
}
