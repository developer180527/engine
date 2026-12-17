// editor_modules_test — a kit's editor part, headless (eng_editor.h, WO-137).
//
// A C fixture part (fixtures/editor_part_fixture.c), named as a kit's
// "editor" in project.json, loaded by editor/core/editor_modules.h as the
// editor loads it at a project's open:
//   - with no editor host, engGetProc has no engEditor* function (a player);
//   - the part's window and Tools item are listed, by key and label;
//   - a part that is missing, or a library with no engEditorModuleEntry, is
//     listed with its reason and the others still load;
//   - the item runs, and its engEditorOpenWindow queues the window;
//   - the window draws on a real libgui Ui through the kit's libgui stubs;
//   - adding after on_load, or an id twice, is refused by name;
//   - project.json keeps "editor" through a load and a save.
#include "editor/core/editor_modules.h"
#include "editor/fonts/roboto_regular.ttf.h"
#include "project/project_context.h"
#include "test_watchdog.h"

#include <libgui.hpp>

#include <cstdio>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

static int g_failures = 0;
#define CHECK(cond, ...) do { if (cond) { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); } \
    else { std::printf("  FAIL  " __VA_ARGS__); std::printf("  (line %d: %s)\n", __LINE__, engGetLastErrorMessage()); ++g_failures; } } while (0)

struct FixtureCounts { int loads, unloads, draws, runs, clicks; EngResult twice, late, open, openMissing; };

int main() {
    testwd::begin("editor_modules_test", 120);
    CHECK(engGetProc("engEditorAddWindow") == nullptr && engGetProc("engEditorAddMenuItem") == nullptr,
          "no editor host: engGetProc has no engEditor* function, as in a player");

    const fs::path root = fs::temp_directory_path() / "engine_editor_modules_test";
    fs::remove_all(root);
    fs::create_directories(root / "assets");
    {
        std::ofstream f(root / "project.json");
        f << "{\"name\":\"edmods\",\"assetRoot\":\"assets\",\"kits\":["
          << "{\"name\":\"fix\",\"module\":\"nowhere.so\",\"editor\":\"" << EDITOR_PART_FIXTURE << "\"},"
          << "{\"name\":\"gone\",\"module\":\"nowhere.so\",\"editor\":\"missing_editor_part.so\"},"
          << "{\"name\":\"notpart\",\"module\":\"nowhere.so\",\"editor\":\"" << NOT_AN_EDITOR_PART << "\"},"
          << "{\"name\":\"plain\",\"module\":\"nowhere.so\"}]}";
    }
    ProjectContext project = ProjectContext::load(root);
    CHECK(project.kits.size() == 4 && project.kits[0].editor == EDITOR_PART_FIXTURE && project.kits[3].editor.empty(),
          "project.json: a kit's \"editor\" is read, and a kit without one has none");

    {
        edmod::Host host;
        CHECK(engGetProc("engEditorAddWindow") && engGetProc("engEditorOpenWindow") && engGetProc("engEditorAddMenuItem"),
              "with the editor's host: engGetProc has them");
        host.load(project);
        const auto& parts = host.parts();
        CHECK(parts.size() == 3, "three kits name an editor part (%zu listed)", parts.size());
        CHECK(parts.size() == 3 && parts[0].loaded && parts[0].name == "fixture" && parts[0].version == "0.1",
              "the fixture loads, by its own name and version");
        CHECK(parts.size() == 3 && !parts[1].loaded && parts[1].error.find("does not exist") != std::string::npos,
              "a missing file is listed with its reason (%s)", parts.size() == 3 ? parts[1].error.c_str() : "-");
        CHECK(parts.size() == 3 && !parts[2].loaded && parts[2].error.find("engEditorModuleEntry") != std::string::npos,
              "a library that is not an editor part says so (%s)", parts.size() == 3 ? parts[2].error.c_str() : "-");

        void* lib = engine::os::openLibrary(EDITOR_PART_FIXTURE);
        auto counts = reinterpret_cast<FixtureCounts* (*)()>(engine::os::librarySymbol(lib, "fixtureCounts"));
        auto addLate = reinterpret_cast<EngResult (*)()>(engine::os::librarySymbol(lib, "fixtureAddLate"));
        CHECK(counts && addLate, "the fixture's own counters are reachable (the same image)");
        if (!counts || !addLate) return 1;
        FixtureCounts& c = *counts();
        CHECK(c.loads == 1, "on_load ran once");
        CHECK(c.twice == ENG_ERROR_REFUSED, "a window id twice is refused");

        CHECK(host.windows().size() == 1 && host.windows()[0].key == "tool:fixture/panel" &&
                  host.windows()[0].title == "Fixture Panel",
              "its window is listed: key tool:fixture/panel, title Fixture Panel");
        CHECK(host.menuItems().size() == 1 && host.menuItems()[0].label == "Fixture Panel",
              "its Tools item is listed");

        CHECK(host.takeOpenRequests().empty(), "nothing asked to open yet");
        CHECK(host.run(0) && c.runs == 1, "the item runs");
        CHECK(c.open == ENG_OK && c.openMissing == ENG_ERROR_NOT_FOUND, "engEditorOpenWindow: its own window yes, another no");
        const std::vector<std::string> open = host.takeOpenRequests();
        CHECK(open.size() == 1 && open[0] == "tool:fixture/panel", "and the editor is asked to show it");
        CHECK(!host.run(5), "an item that is not there does not run");

        CHECK(addLate() == ENG_ERROR_REFUSED, "a window added after on_load is refused: %s", engGetLastErrorMessage());

        {
            libgui::Ui ui{s_robotoRegularTtf, sizeof(s_robotoRegularTtf)};
            ui.begin_frame(640, 480, 1, 1.0f / 60);
            const bool drew = host.draw("tool:fixture/panel", ui.raw());
            ui.end_frame();
            CHECK(drew && c.draws == 1, "the window draws on a real libgui Ui, through the kit's libgui stubs");
            CHECK(!host.draw("tool:fixture/other", ui.raw()), "a key no part has draws nothing");
        }

        host.unloadAll();
        CHECK(c.unloads == 1 && host.windows().empty() && host.menuItems().empty() && host.parts().empty(),
              "closing: on_unload once, and its windows and items gone");
    }
    CHECK(engGetProc("engEditorAddWindow") == nullptr, "the host gone, the functions go with it");

    project.kits[0].editor = "parts/fixture_editor.so";
    CHECK(project.save(), "project.json saved");
    ProjectContext again = ProjectContext::load(root);
    CHECK(again.kits.size() == 4 && again.kits[0].editor == "parts/fixture_editor.so" && again.kits[3].editor.empty(),
          "and \"editor\" is kept through the save, absent where it was absent");

    testwd::end();
    std::printf(g_failures ? "\nFAILED: %d\n" : "\nall passed\n", g_failures);
    return g_failures ? 1 : 0;
}
