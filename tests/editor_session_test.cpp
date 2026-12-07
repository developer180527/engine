// editor_session_test — the editor without its UI (WO-105).
//
// EditorSession is what the ImGui and libgui editors share: open a project
// and its scene, Play, Pause, Stop, save, the commands, and the reasons to
// draw. Driven here headless, with no window and no GUI toolkit, so what a
// button does is checked once for both front ends.
#include "editor/core/session.h"
#include "project/project_scaffold.h"
#include "runtime/platform/headless_platform.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>

namespace fs = std::filesystem;
namespace { int g_failures = 0; }
#define CHECK(cond, ...) do {                                                       \
    if (!(cond)) { std::printf("  FAIL  " __VA_ARGS__); std::printf("  (%s:%d)\n", __FILE__, __LINE__); ++g_failures; } \
    else { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); }            \
} while (0)

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("editor_session_test: the editor's UI-free half\n");

    const fs::path root = fs::temp_directory_path() / "engine_editor_session_test";
    fs::remove_all(root);
    std::string error;
    if (!project::create(root, "Session", "basic3d", error)) {
        std::printf("  FAIL  the project could not be made: %s\n", error.c_str());
        return 1;
    }
    // A kit that is not there: Play still starts, and the session says so once.
    {
        nlohmann::json j;
        { std::ifstream in(root / "project.json"); in >> j; }
        j["kits"] = nlohmann::json::array({{{"name", "missing"}, {"module", "no/such/kit.so"}}});
        std::ofstream(root / "project.json") << j.dump(2);
    }

    EngineRuntime rt;
    EngineConfig cfg;
    cfg.projectRoot = root;
    cfg.defaultScene = false;
    CHECK(rt.init(cfg, std::make_unique<HeadlessPlatform>()) && rt.hasProject(), "the project opens headless");

    {
        EditorSession s(rt, nullptr);
        s.setRegistry(&rt.assetLib());
        s.setProjectRoot(rt.project().projectRoot);
        s.init();
        // The selection a previous session saved (by its Name) is restored.
        std::ofstream(root / "editor.json") << R"({"selectedEntity": "Sun"})";
        s.setProject(rt.project());
        {
            const Name* n = s.editor().selected.is_alive() ? s.editor().selected.try_get<Name>() : nullptr;
            CHECK(n && n->value == "Sun", "the saved selection is selected again (BUG-0258)");
        }
        int named = 0;
        rt.ctx().ecs.each([&](flecs::entity, const Name&) { ++named; });
        CHECK(named > 0 && s.projectRoot() == rt.project().projectRoot, "its scene is open: %d named entities", named);
        CHECK(&s.buildCtx().ecs == &rt.ctx().ecs, "the panels' context is the edited world");

        std::printf("\n-- Play, Pause, Stop --\n");
        CHECK(!s.playing() && s.editor().simState == SimState::Editing, "it opens editing");
        s.play();
        CHECK(s.playing() && rt.simulating(), "Play starts the simulation");
        CHECK(s.takeKitLoadFailed() && !s.takeKitLoadFailed(), "a kit that would not load is reported, once");
        s.pause();
        CHECK(s.editor().simState == SimState::Paused && rt.simulating(), "Pause holds it");
        s.togglePlay();
        CHECK(s.playing(), "Play/Pause again resumes it");
        CHECK(s.runCommand(cmd::PlayPause) && s.editor().simState == SimState::Paused, "and the command pauses it");
        s.stop();
        CHECK(s.editor().simState == SimState::Editing && !rt.simulating(), "Stop returns to editing");
        s.stop();
        CHECK(s.editor().simState == SimState::Editing, "Stop again does nothing");

        std::printf("\n-- commands --\n");
        const fs::path scene = root / rt.project().lastScene;
        const fs::path cooked = root / ".cache" / "scenes" / (scene.stem().string() + ".cooked");
        fs::remove(cooked);
        CHECK(s.runCommand(cmd::Save) && fs::exists(scene) && fs::exists(cooked), "Save writes the scene and cooks it");
        CHECK(s.runCommand(cmd::Undo) && s.runCommand(cmd::Redo), "Undo and Redo are the session's");
        CHECK(!s.runCommand(cmd::Settings), "Settings is the front end's: it opens a window");

        std::printf("\n-- Copy, Paste, Cut --\n");
        {
            flecs::world& w = rt.ctx().ecs;
            flecs::entity cube;
            w.each([&](flecs::entity e, const Name& n) { if (!cube && n.value == "Cube") cube = e; });
            CHECK(cube.is_alive(), "the scene has its Cube");
            s.editor().selected = flecs::entity{};
            CHECK(!s.copySelection() && !s.canPaste(), "Copy with nothing selected copies nothing");
            s.editor().selected = cube;
            CHECK(s.runCommand(cmd::Copy) && s.canPaste(), "Copy takes the selection");
            const flecs::entity a = s.paste();
            const Name* an = a.is_alive() ? a.try_get<Name>() : nullptr;
            CHECK(a.is_alive() && a != cube && an && an->value == "Cube (2)" && s.editor().selected == a,
                  "Paste makes a copy, named apart and selected (%s)", an ? an->value.c_str() : "-");
            CHECK(a.is_alive() && EntitySerde::stableIdOf(a) != EntitySerde::stableIdOf(cube) &&
                  a.get<Transform>().position.x == cube.get<Transform>().position.x, "with an id of its own, where the original is");
            s.runCommand(cmd::Undo);
            CHECK(!a.is_alive(), "one undo step takes it away");
            // Cut: Copy, and the front end's Delete. The copy outlives its original.
            s.editor().undoStack.pushEntityDelete(cube);
            cube.destruct();
            const flecs::entity b = s.paste();
            const Name* bn = b.is_alive() ? b.try_get<Name>() : nullptr;
            CHECK(bn && bn->value == "Cube", "pasted after its original is gone, it takes the name back (%s)", bn ? bn->value.c_str() : "-");
            CHECK(s.paste().is_alive(), "and pastes again");
            s.play();
            CHECK(!s.canPaste() && !s.paste(), "not while playing (the play boundary)");
            s.stop();
        }

        std::printf("\n-- Step Frame, Frame Selected --\n");
        {
            float view[16], proj[16];
            s.sceneCamera(view, proj);
            s.play();
            s.pause();
            const uint64_t t0 = rt.simulationTicks();
            s.tickWorld(1.0f / 60.0f, view, proj, false);
            CHECK(rt.simulationTicks() == t0, "paused, a frame steps nothing");
            CHECK(s.runCommand(cmd::StepFrame), "Step Frame is the session's");
            s.tickWorld(1.0f / 60.0f, view, proj, false);
            const uint64_t t1 = rt.simulationTicks();
            s.tickWorld(1.0f / 60.0f, view, proj, false);
            CHECK(t1 == t0 + 1 && rt.simulationTicks() == t1, "paused, Step Frame is one step (%llu), and only one",
                  (unsigned long long)(t1 - t0));
            s.stop();
            s.runCommand(cmd::StepFrame);
            CHECK(rt.simulationTicks() == t1, "editing, it does nothing");

            flecs::entity sun;
            rt.ctx().ecs.each([&](flecs::entity e, const Name& n) { if (!sun && n.value == "Sun") sun = e; });
            s.editor().selected = sun;
            const bx::Vec3 f = s.camera().forward();
            CHECK(s.runCommand(cmd::FrameSelected), "Frame Selected is the session's");
            float m[16];
            getWorldMatrix(sun, m);
            const bx::Vec3 to = bx::sub({m[12], m[13], m[14]}, s.camera().position);
            const float along = bx::dot(to, f);
            CHECK(along > 0.5f && bx::length(bx::sub(to, bx::mul(f, along))) < 1e-3f,
                  "the camera looks at the selection, from %.1f away, its direction kept", along);
            s.editor().selected = flecs::entity{};
            CHECK(!s.frameSelected(), "with nothing selected it does nothing");
        }

        std::printf("\n-- the scene files --\n");
        {
            flecs::world& w = rt.ctx().ecs;
            auto named = [&] { int n = 0; w.each([&](flecs::entity, const Name&) { ++n; }); return n; };
            auto lastScene = [&] {
                nlohmann::json j;
                std::ifstream(root / "project.json") >> j;
                return j.value("lastScene", std::string());
            };
            const std::string mainRel = s.sceneRel();
            int onDisk = 0;
            {
                nlohmann::json j;
                std::ifstream(root / mainRel) >> j;
                onDisk = (int)j["entities"].size();
            }
            s.reloadScene();
            s.reloadScene();
            const int mainCount = named();
            CHECK(mainCount == onDisk, "Reload Scene, twice, is the scene as on disk, not added to it: %d named of %d (BUG-0274)",
                  mainCount, onDisk);
            const std::vector<std::string> files = s.sceneFiles();
            CHECK(files.size() == 1 && files[0] == mainRel && mainRel == rt.project().lastScene,
                  "the project's scenes are listed, relative to it (%s)", mainRel.c_str());

            std::string why;
            CHECK(!s.newScene("../out", why) && !s.newScene("", why), "a scene's name is a plain file name: %s", why.c_str());
            CHECK(s.newScene("Second", why) && named() == 0 && !s.editor().undoStack.canUndo(),
                  "New Scene opens an empty one, with nothing to undo");
            CHECK(s.sceneRel() == "assets/scenes/Second.scene" && lastScene() == s.sceneRel()
                      && fs::exists(root / s.sceneRel()),
                  "made beside the others, and the project's scene now");
            CHECK(!s.newScene("Second", why), "not over one that exists: %s", why.c_str());
            w.entity().set<Name>({"Thing"}).set<Transform>({});
            CHECK(s.saveSceneAs("Third", why) && s.sceneRel() == "assets/scenes/Third.scene"
                      && fs::exists(root / s.sceneRel()) && named() == 1,
                  "Save As writes it to a new file, which is the open one");
            const std::vector<std::string> recent = s.recentScenes();
            CHECK(recent.size() == 3 && recent[0] == "assets/scenes/Third.scene" && recent[2] == mainRel,
                  "the recent scenes, newest first (%zu)", recent.size());
            s.play();
            CHECK(!s.openScene(mainRel, why) && s.sceneRel() == "assets/scenes/Third.scene",
                  "not while playing: %s", why.c_str());
            s.stop();
            CHECK(s.openScene(mainRel, why) && named() == mainCount && s.sceneRel() == mainRel && lastScene() == mainRel,
                  "Open Scene puts the first one back as it was: %d named", named());
            CHECK(s.openScene("assets/scenes/Third.scene", why) && named() == 1, "and the one saved as, with its entity");
            CHECK(s.openScene(mainRel, why), "back to the first");
            CHECK(!s.openScene("assets/scenes/none.scene", why), "a scene that is not there: %s", why.c_str());
        }

        std::printf("\n-- reasons to draw --\n");
        const double now = EditorSession::seconds();
        s.redraw().drawn(now);
        UiActivity typing;
        typing.input = true;
        s.findReasons(typing);
        CHECK(s.redraw().active(EditorSession::seconds()), "input is a reason to draw");
        s.play();
        s.findReasons({});
        CHECK(s.redraw().active(EditorSession::seconds()), "and so is playing");
        s.stop();
        s.shutdown();
    }
    rt.shutdown();
    fs::remove_all(root);

    if (g_failures) {
        std::printf("\neditor_session_test: %d FAILURE(S)\n", g_failures);
        return 1;
    }
    std::printf("\neditor_session_test: all passed\n");
    return 0;
}
