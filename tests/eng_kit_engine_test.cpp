// eng_kit_engine_test: a project's kit reaches the engine, and keeps data for
// one world (WO-111 step 6). In a program it is the program's engine; in the
// editor it is a stand-in. Either way a kit cannot step, end or take over the
// engine from inside a frame.
#include <eng/engine.h>

#include "assetlib/scene_asset.h"
#include "assets/cooked_scene.h"
#include "capi/eng_internal.h"
#include "runtime/platform/headless_platform.h"
#include "runtime/runtime.h"
#include "runtime/runtime_context.h"

#include <nlohmann/json.hpp>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>

namespace fs = std::filesystem;
static int g_failures = 0;
#define CHECK(c, ...) do { const bool good_ = (c); std::printf(good_ ? "  ok    " : "  FAIL  "); std::printf(__VA_ARGS__); \
                           std::printf("\n"); if (!good_) ++g_failures; } while (0)

// fixtures/cpp_module_engine.cpp's
struct Seen {
    uint32_t engine, steps;
    int32_t step, pump, destroy, create, window, cap, get, quit, end, run;
    uint32_t windows, has_window;
};
static Seen seenIn(EngWorld* w) {
    Seen s{};
    const EngResult r = engGetComponent(w, engFindEntity(w, "seen"), engFindComponent(w, "probe.Seen"), &s, sizeof s);
    if (r != ENG_OK) std::printf("  (%s)\n", engGetLastErrorMessage());
    return s;
}
static bool frameRefused(const Seen& s) {
    return s.step == ENG_ERROR_REFUSED && s.pump == ENG_ERROR_REFUSED && s.run == ENG_ERROR_REFUSED && s.destroy == ENG_ERROR_REFUSED &&
           s.create == ENG_ERROR_REFUSED && s.window == ENG_ERROR_REFUSED && s.end == ENG_ERROR_REFUSED;
}
static fs::path makeProject() {
    const fs::path root = fs::temp_directory_path() / "eng_kit_engine_test";
    fs::remove_all(root);
    fs::create_directories(root / "assets");
    fs::create_directories(root / ".cache" / "scenes");
    std::ofstream(root / "project.json") << "{\"name\":\"probe\",\"assetRoot\":\"assets\",\"lastScene\":\"scenes/main.scene\",\"kits\":["
                                         << "{\"name\":\"probe\",\"module\":\"" << fs::path(CPP_KIT_ENGINE).generic_string() << "\"}]}";
    assetlib::SceneAsset scene;
    cooked_scene::encode({{"version", 1}, {"entities", {{{"id", 1}, {"name", "thing"}}}}}, scene);
    assetlib::saveScene(scene, root / ".cache" / "scenes" / "main.cooked");
    return root;
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const fs::path root = makeProject();

    std::printf("-- in a program --\n");
    for (int round = 0; round < 2; ++round) {   // round 1: the program holds the world too
        const std::string path = root.string();
        EngEngineDesc d = ENG_INIT(EngEngineDesc);
        d.api_version = ENG_API_VERSION;
        d.project_path = path.c_str();
        EngEngine* e = nullptr;
        EngWorld* w = nullptr;
        CHECK(engCreateEngine(&d, &e) == ENG_OK, "an engine with a project");
        if (round == 1) CHECK(engCreateWorld(e, nullptr, &w) == ENG_OK, "and the program's hold on its world");
        EngResult r = engStepWithDelta(e, 1.0 / 60.0, nullptr);
        CHECK(r == ENG_OK, "a step, its kit trying to take the frame (%s)", engGetLastErrorMessage());
        if (!w) CHECK(engCreateWorld(e, nullptr, &w) == ENG_OK, "the world, from between frames");
        EngEngine* got = nullptr;
        CHECK(engGetWorldEngine(w, &got) == ENG_OK && got == e, "the world's engine is the program's");
        const Seen s = seenIn(w);
        CHECK(s.engine == ENG_TRUE && s.steps == 1, "the kit has the engine, and ran one step (%u)", s.steps);
        CHECK(frameRefused(s), "step, pump, run, destroy, and worlds and windows: refused inside the frame (%d %d %d %d %d %d %d)", s.step,
              s.pump, s.run, s.destroy, s.create, s.window, s.end);
        CHECK(s.cap == ENG_OK, "it may cap the frame rate");
        CHECK(s.get == ENG_ERROR_NOT_FOUND && s.windows == 0, "there is no window, headless (%d, %u)", s.get, s.windows);
        engStepWithDelta(e, 1.0 / 60.0, nullptr);
        CHECK(engIsRunning(e) == ENG_TRUE, "running");
        for (int i = 0; i < 3 && engIsRunning(e); ++i) engStepWithDelta(e, 1.0 / 60.0, nullptr);
        CHECK(engIsRunning(e) == ENG_FALSE, "the kit requested quit: the program stops");
        if (round == 1) CHECK(engDestroyWorld(w) == ENG_OK, "the program lets go of its world");
        CHECK(engDestroyEngine(e) == ENG_OK, "and ends the engine, the kit trying all of it again");
        CHECK(engGetWorldEngine(w, &got) == ENG_ERROR_STALE_HANDLE && !got, "the world has ended: STALE_HANDLE");
    }

    std::printf("-- in the editor --\n");
    {
        EngineConfig cfg;
        cfg.projectRoot = root;
        cfg.defaultScene = cfg.openAssetDatabase = false;
        EngineRuntime rt;
        CHECK(rt.init(cfg, std::make_unique<HeadlessPlatform>()), "a host");
        rt.attachPlugins();
        static int quits = 0;
        engInternalHostCModules(&rt, nullptr, [] { ++quits; });
        EngEngine* kept = nullptr;
        for (int play = 1; play <= 2; ++play) {
            CHECK(rt.startSimulation(EngineRuntime::SimMode::Snapshot), "Play %d", play);
            EngWorld* w = engInternalAcquireKitWorld(&rt, rt.simWorld());
            rt.tickNoRender(1.0f / 60.0f);
            while (seenIn(w).steps == 0) rt.tickNoRender(1.0f / 60.0f);
            const Seen s = seenIn(w);
            CHECK(s.engine == ENG_TRUE && s.steps == 1, "the kit has an engine, running; its own count is of this Play (%u)", s.steps);
            CHECK(frameRefused(s) && s.cap == ENG_ERROR_REFUSED, "the frame is the host's: all refused");
            CHECK(s.get == ENG_ERROR_NOT_FOUND && s.windows == 0, "and so is the window");
            CHECK(engGetWorldEngine(w, &kept) == ENG_OK, "its engine");
            for (int i = 0; i < 4; ++i) rt.tickNoRender(1.0f / 60.0f);
            CHECK(quits == play && engIsRunning(kept) == ENG_FALSE, "its quit reached the host (%d)", quits);
            engInternalReleaseKitWorld(w);
            rt.stopSimulation();
        }
        rt.shutdown();
    }
    // A kit project.json names that is not there: the engine does not start
    // without it, and says which (BUG-0177: it ran on, and a player said
    // "no errors").
    std::printf("-- a kit that is not there --\n");
    {
        std::ofstream(root / "project.json") << "{\"name\":\"probe\",\"assetRoot\":\"assets\",\"lastScene\":\"scenes/main.scene\","
                                             << "\"kits\":[{\"name\":\"probe\",\"module\":\"kits/nothere.so\"}]}";
        const std::string path = root.string();
        EngEngineDesc d = ENG_INIT(EngEngineDesc);
        d.api_version = ENG_API_VERSION;
        d.project_path = path.c_str();
        EngEngine* e = nullptr;
        CHECK(engCreateEngine(&d, &e) == ENG_OK, "an engine with that project");
        const EngResult r = engStepWithDelta(e, 1.0 / 60.0, nullptr);
        const std::string why = engGetLastErrorMessage();
        CHECK(r == ENG_ERROR_NOT_FOUND && why.find("kit 'probe' did not load") != std::string::npos &&
              why.find("nothere") != std::string::npos, "the first step refuses, naming the kit and its file: %s", why.c_str());
        CHECK(engDestroyEngine(e) == ENG_OK, "and the engine still ends cleanly");
    }

    std::printf(g_failures ? "eng_kit_engine_test: %d FAILED\n" : "eng_kit_engine_test: passed\n", g_failures);
    return g_failures ? 1 : 0;
}
