// game_screen_test — the game's window as project data, and the editor's Game
// View as the game's screen.
//
//   1. project.json's "window" block: read (mode, size, resizable,
//      userModeChange), a mode it does not know said and ignored, written back
//      as read, and no block written for a project that never had one
//   2. engGetProjectWindowDesc: the desc a game made from the project opens
//      its window with (fullscreen only: the mode and NO_USER_MODE_CHANGE);
//      the defaults with no block
//   3. fitGameScreen: a fullscreen game shows the monitor's shape letterboxed
//      into the Game View, its UI at the monitor's logical size; a fixed
//      window its own size, never scaled up; a resizable one the panel; the
//      target on the pixel grid
//   4. toGameScreen: a point in the picture as a point on the game's screen,
//      and outside it, not
#include <eng/engine.h>

#include "editor/core/game_screen.h"
#include "project/project_context.h"

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;
namespace { int g_failures = 0; }
#define CHECK(cond, ...) do {                                       \
    if (!(cond)) { std::printf("  FAIL  " __VA_ARGS__); std::printf("  (%s:%d)\n", __FILE__, __LINE__); ++g_failures; } \
    else { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); } \
} while (0)

namespace {

bool near(float a, float b) { return std::fabs(a - b) < 1e-3f; }

fs::path project(const char* name, const std::string& windowBlock) {
    const fs::path root = fs::temp_directory_path() / name;
    std::error_code ec;
    fs::create_directories(root / "assets", ec);
    fs::create_directories(root / ".cache" / "scenes", ec);
    std::ofstream(root / ".cache" / "scenes" / "main.cooked") << "";   // engCreateEngine asks only that it exists
    std::ofstream f(root / "project.json");
    f << "{\"name\":\"Fullscreen Game\",\"assetRoot\":\"assets\",\"lastScene\":\"scenes/main.scene\""
      << (windowBlock.empty() ? "" : ",\"window\":" + windowBlock) << "}";
    return root;
}

EngEngine* engineOn(const fs::path& root) {
    EngEngineDesc d = ENG_INIT(EngEngineDesc);
    d.api_version = ENG_API_VERSION;
    d.app_name = "game_screen_test";
    const std::string path = root.string();
    d.project_path = path.c_str();
    EngEngine* e = nullptr;
    return engCreateEngine(&d, &e) == ENG_OK ? e : nullptr;
}

}  // namespace

int main() {
    std::printf("game_screen_test\n");
    using W = ProjectContext::Window;

    // 1. The block, read and written.
    {
        const fs::path root = project("engine_game_screen_full",
            R"({"mode":"borderless_fullscreen","userModeChange":false,"note":"kept"})");
        ProjectContext p = ProjectContext::load(root);
        CHECK(p.window.mode == W::Mode::BorderlessFullscreen && p.window.fullscreen(), "the mode is read");
        CHECK(!p.window.userModeChange && p.window.resizable, "userModeChange false, resizable by default");
        CHECK(p.window.width == 0 && p.window.height == 0, "no size: the default");
        CHECK(p.save(), "saved");
        const ProjectContext again = ProjectContext::load(root);
        CHECK(again.window.mode == W::Mode::BorderlessFullscreen && !again.window.userModeChange,
              "and read back the same");
        CHECK(again.window.raw.value("note", std::string()) == "kept", "a key it does not model is kept");

        const fs::path fixed = project("engine_game_screen_fixed",
            R"({"mode":"windowed","width":1280,"height":720,"resizable":false})");
        const ProjectContext f = ProjectContext::load(fixed);
        CHECK(f.window.mode == W::Mode::Windowed && f.window.width == 1280 && f.window.height == 720 &&
              !f.window.resizable, "a fixed window: its size, not resizable");

        const fs::path bad = project("engine_game_screen_bad", R"({"mode":"kiosk","width":640})");
        const ProjectContext b = ProjectContext::load(bad);
        CHECK(b.window.mode == W::Mode::Windowed, "a mode it does not know: windowed");
        CHECK(b.window.width == 0 && b.window.height == 0, "a width without a height: no size");

        const fs::path none = project("engine_game_screen_none", "");
        ProjectContext n = ProjectContext::load(none);
        CHECK(n.window.raw.is_null() && !n.window.fullscreen(), "no block: the default window");
        CHECK(n.save(), "saved");
        std::ifstream in(none / "project.json");
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        CHECK(text.find("\"window\"") == std::string::npos, "and no block is written for it");
    }

    // 2. The C API's desc.
    {
        EngEngine* e = engineOn(project("engine_game_screen_full",
            R"({"mode":"borderless_fullscreen","userModeChange":false})"));
        CHECK(e != nullptr, "an engine on the project: %s", engGetLastErrorMessage());
        if (e) {
            EngWindowDesc d = ENG_INIT(EngWindowDesc);
            CHECK(engGetProjectWindowDesc(e, &d) == ENG_OK, "its window desc");
            CHECK(d.mode == ENG_WINDOW_MODE_BORDERLESS_FULLSCREEN, "borderless fullscreen");
            CHECK((d.flags & ENG_WINDOW_NO_USER_MODE_CHANGE) && !(d.flags & ENG_WINDOW_FIXED_SIZE),
                  "the player cannot leave it; not a fixed size");
            CHECK(d.title && std::string(d.title) == "Fullscreen Game", "the title is the project's name");
            EngWindowDesc unset{};
            CHECK(engGetProjectWindowDesc(e, &unset) == ENG_ERROR_INVALID_ARGUMENT, "struct_size unset: refused");
            CHECK(engGetProjectWindowDesc(e, nullptr) == ENG_ERROR_INVALID_ARGUMENT, "NULL: refused");
            engDestroyEngine(e);
        }
        EngEngine* f = engineOn(project("engine_game_screen_fixed",
            R"({"width":1280,"height":720,"resizable":false})"));
        if (f) {
            EngWindowDesc d = ENG_INIT(EngWindowDesc);
            CHECK(engGetProjectWindowDesc(f, &d) == ENG_OK && d.mode == ENG_WINDOW_MODE_WINDOWED &&
                  d.width == 1280 && d.height == 720 && d.flags == ENG_WINDOW_FIXED_SIZE,
                  "a fixed window: windowed, 1280 x 720, FIXED_SIZE only");
            engDestroyEngine(f);
        }
        EngEngine* n = engineOn(project("engine_game_screen_none", ""));
        if (n) {
            EngWindowDesc d = ENG_INIT(EngWindowDesc);
            CHECK(engGetProjectWindowDesc(n, &d) == ENG_OK && d.mode == ENG_WINDOW_MODE_WINDOWED && d.width == 0 &&
                  d.flags == 0, "no block: windowed, the default size, no flags");
            engDestroyEngine(n);
        }
    }

    // 3. The Game View's fit. A 1512 x 982 monitor (an M4 Pro's in points) in
    // an 800 x 600 panel at 2 pixels a point.
    {
        W full;
        full.mode = W::Mode::BorderlessFullscreen;
        const GameScreenFit f = fitGameScreen(full, 1512, 982, 800, 600, 2.0f);
        CHECK(f.valid() && near(f.screenW, 1512) && near(f.screenH, 982), "fullscreen: the monitor's screen");
        CHECK(near(f.boxW, 800) && f.boxH < 600 && std::fabs(f.boxW / f.boxH - 1512.0f / 982.0f) < 0.01f,
              "its shape, as wide as the panel, bars above and below (%.1f x %.1f)", f.boxW, f.boxH);
        CHECK(f.targetW == 1600 && f.targetH == (int)std::lround(982.0 * 800 / 1512 * 2), "the target at the panel's pixels");
        CHECK(near(f.boxW * 2.0f, (float)f.targetW) && near(f.boxH * 2.0f, (float)f.targetH), "the box on the pixel grid");
        CHECK(near(f.uiScale * f.screenW, (float)f.targetW), "the UI's scale fills the target");
        const GameScreenFit tall = fitGameScreen(full, 1512, 982, 400, 900, 1.0f);
        CHECK(near(tall.boxW, 400) && tall.boxH < 900, "a tall panel: bars above and below");
        const GameScreenFit wide = fitGameScreen(full, 1512, 982, 1600, 300, 1.0f);
        CHECK(near(wide.boxH, 300) && wide.boxW < 1600, "a wide panel: bars at the sides");

        W fixed;
        fixed.width = 640; fixed.height = 360; fixed.resizable = false;
        const GameScreenFit s = fitGameScreen(fixed, 1512, 982, 800, 600, 2.0f);
        CHECK(near(s.boxW, 640) && near(s.boxH, 360) && near(s.screenW, 640), "a small fixed window: 1:1, not scaled up");
        const GameScreenFit big = fitGameScreen(fixed, 1512, 982, 320, 600, 1.0f);
        CHECK(near(big.boxW, 320) && near(big.boxH, 180) && near(big.screenW, 640), "a larger one: scaled down");

        W resizable;
        const GameScreenFit r = fitGameScreen(resizable, 1512, 982, 700, 500, 2.0f);
        CHECK(near(r.boxW, 700) && near(r.boxH, 500) && near(r.screenW, 700) && near(r.uiScale, 2.0f),
              "resizable: the panel is the window");
        CHECK(!fitGameScreen(full, 1512, 982, 0, 0, 2.0f).valid(), "no panel yet: no fit");
        const GameScreenFit noMonitor = fitGameScreen(full, 0, 0, 700, 500, 1.0f);
        CHECK(near(noMonitor.boxW, 700), "fullscreen with no monitor known: the panel");
    }

    // 4. Points.
    {
        W full;
        full.mode = W::Mode::BorderlessFullscreen;
        const GameScreenFit f = fitGameScreen(full, 1600, 1000, 800, 500, 1.0f);
        float gx = 0, gy = 0;
        CHECK(toGameScreen(f, 100, 50, 500, 300, gx, gy) && near(gx, 800) && near(gy, 500),
              "the picture's centre is the screen's (%.1f, %.1f)", gx, gy);
        CHECK(toGameScreen(f, 100, 50, 100, 50, gx, gy) && near(gx, 0) && near(gy, 0), "its corner, the origin");
        CHECK(!toGameScreen(f, 100, 50, 99, 300, gx, gy), "left of it: outside");
        CHECK(!toGameScreen(f, 100, 50, 500, 550, gx, gy), "below it: outside");
    }

    std::printf(g_failures ? "FAILED: %d\n" : "all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
