// eng_module_shared_world_test — a program's module stops completely in a world
// the project's kits still hold (BUG-0159).
//
// engCreateWorld shares the simulation's world with the project's C kits. When
// the program destroyed its handle, the kits still held the world, so it was
// not torn down, and a linked-in module's systems kept running after its
// on_world_stop: called with the world_state the module had let go of (a
// use-after-free for a module that frees it there, as eng_module.h says it
// may), and named, so the next engCreateWorld failed ("a system named
// 'prog.tick' exists"). The project's own kits never had this: what they
// create is theirs and goes when they stop. A program's modules now get the
// same.
#include <eng/engine.h>

#include "assetlib/scene_asset.h"
#include "assets/cooked_scene.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;

static int g_bad = 0;
// c is evaluated once: the checks below make the calls they check.
#define CHECK(c, ...) do { const bool ok_ = (c); std::printf(ok_ ? "  ok    " : "  FAIL  "); \
                           std::printf(__VA_ARGS__); std::printf("\n"); if (!ok_) ++g_bad; } while (0)

struct WorldData { bool stopped = false; };
static int  g_calls = 0, g_callsStopped = 0;
static bool g_failStart = false;

static void tick(const EngSystemContext* ctx, const EngQueryBatch*) {
    ++g_calls;
    if (static_cast<WorldData*>(ctx->user)->stopped) ++g_callsStopped;
}
static EngResult onStart(EngWorld* w, void*, void** ws) {
    auto* d = new WorldData;
    EngSystemDesc sd = ENG_INIT(EngSystemDesc);
    sd.phase = ENG_PHASE_FIXED_UPDATE;
    sd.name = "prog.tick";
    sd.fn = tick;
    sd.user = d;   // eng_module.h: world_state given to a system as its user
    EngSystem s = 0;
    const EngResult r = engCreateSystem(w, &sd, &s);
    if (r != ENG_OK || g_failStart) {
        // Not deleted: a system left running would read it, and the test
        // counts that rather than crashing on it.
        d->stopped = true;
        return r != ENG_OK ? r : ENG_ERROR_REFUSED;
    }
    *ws = d;
    return ENG_OK;
}
static void onStop(EngWorld*, void*, void* ws) {
    static_cast<WorldData*>(ws)->stopped = true;   // a real module would free it here
}
static const EngModuleDesc kProg = {sizeof(EngModuleDesc), ENG_API_VERSION, "prog", "1", nullptr, 0, 0,
                                    nullptr, nullptr, onStart, onStop};

static fs::path makeProject() {
    const fs::path root = fs::current_path() / "eng_module_shared_world_work";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "assets");
    fs::create_directories(root / ".cache" / "scenes");
    std::ofstream(root / "project.json")
        << "{\"name\":\"shared\",\"assetRoot\":\"assets\",\"lastScene\":\"scenes/main.scene\","
           "\"kits\":[{\"name\":\"counter\",\"module\":\"" C_KIT_COUNTER "\"}]}";
    assetlib::SceneAsset scene;
    cooked_scene::encode({{"version", 1}, {"entities", {{{"id", 1}, {"name", "thing"}}}}}, scene);
    assetlib::saveScene(scene, root / ".cache" / "scenes" / "main.cooked");
    return root;
}

static void steps(EngEngine* e, int n) { for (int i = 0; i < n; ++i) engStepWithDelta(e, 1.0 / 60.0, nullptr); }

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("eng_module_shared_world_test\n");
    const std::string path = makeProject().string();
    const EngModuleDesc* mods[] = {&kProg};
    EngEngineDesc d = ENG_INIT(EngEngineDesc);
    d.api_version = ENG_API_VERSION;
    d.app_name = "eng_module_shared_world_test";
    d.pacing = ENG_PACING_HOST;
    d.project_path = path.c_str();
    d.modules = mods;
    d.module_count = 1;
    EngEngine* e = nullptr;
    if (engCreateEngine(&d, &e) != ENG_OK) { std::printf("FAIL create: %s\n", engGetLastErrorMessage()); return 1; }

    EngWorld* w = nullptr;
    CHECK(engCreateWorld(e, nullptr, &w) == ENG_OK, "a world, shared with the project's kit");
    steps(e, 3);
    CHECK(g_calls == 3, "the module's system runs (%d)", g_calls);

    CHECK(engDestroyWorld(w) == ENG_OK, "the program lets its world go; the kit still holds it");
    g_calls = g_callsStopped = 0;
    steps(e, 3);
    CHECK(g_calls == 0 && g_callsStopped == 0,
          "after on_world_stop the module's system is gone (%d call(s), %d with the stopped world_state)",
          g_calls, g_callsStopped);

    w = nullptr;
    const EngResult again = engCreateWorld(e, nullptr, &w);
    CHECK(again == ENG_OK, "the world can be made again (%d: %s)", (int)again, again ? engGetLastErrorMessage() : "");
    g_calls = g_callsStopped = 0;
    steps(e, 3);
    CHECK(g_calls == 3 && g_callsStopped == 0, "and the module runs in it once a step (%d, %d stale)",
          g_calls, g_callsStopped);
    if (w) engDestroyWorld(w);

    // A failing on_world_start in the shared world leaves nothing running.
    g_failStart = true;
    w = nullptr;
    CHECK(engCreateWorld(e, nullptr, &w) != ENG_OK && !w, "an on_world_start that fails fails engCreateWorld");
    g_calls = g_callsStopped = 0;
    steps(e, 3);
    CHECK(g_calls == 0, "and what it made before failing does not run (%d call(s))", g_calls);
    g_failStart = false;
    w = nullptr;
    CHECK(engCreateWorld(e, nullptr, &w) == ENG_OK, "nor stops the next world being made");
    if (w) engDestroyWorld(w);

    engDestroyEngine(e);
    std::printf(g_bad ? "FAILED (%d)\n" : "PASSED (%d failures)\n", g_bad);
    return g_bad ? 1 : 0;
}
