// The editor on libgui (WO-105): boot, open a project, run. The ImGui
// editor's main.cpp, less ImGui. The project hub is not on libgui yet, so a
// project comes from the command line or is the last one opened.
//
//   editor <project-dir> [--frames N] [--smoke]
#include "assets/cookers/cook_service.h"
#include "core/logger.h"
#include "editor/libgui/libgui_editor.h"
#include "project/known_projects.h"
#include "project/project_context.h"
#include "runtime/input/input_system.h"
#include "runtime/platform/platform.h"
#include "runtime/runtime.h"
#include "scene/entity_serializer.h"   // EntitySerde::scenePacker

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>

int main(int argc, char** argv) {
    EngineConfig cfg;
    cfg.autoDetectProject = false;
    // libgui's mesh comes from bgfx's transient pools every frame, as ImGui's
    // did: the same floor, so busy panels do not grow the pool.
    cfg.transientVbReserve = 1u << 20;
    cfg.transientIbReserve = 256u << 10;
    long frameLimit = 0;
    bool smoke = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--frames" && i + 1 < argc) frameLimit = std::strtol(argv[++i], nullptr, 10);
        else if (a == "--smoke") smoke = true;
        else if (std::filesystem::is_directory(a)) cfg.projectRoot = a;
    }
    if (cfg.projectRoot.empty()) {
        cfg.projectRoot = ProjectContext::loadLastProjectPath();
        if (cfg.projectRoot.empty()) {
            std::fprintf(stderr, "editor: name a project directory (the project hub is not on libgui yet)\n");
            return 2;
        }
        LOG_INFO("Project", "Opening the last project: %s", cfg.projectRoot.string().c_str());
    }

    auto platform = makeDefaultPlatform();
    auto* plat = platform.get();
    EngineRuntime runtime;
    if (!runtime.init(cfg, std::move(platform)) || !runtime.hasProject()) {
        std::fprintf(stderr, "editor: %s did not open as a project\n", cfg.projectRoot.string().c_str());
        return 1;
    }
    // The game's input during Play. On SDL3 the platform's pump owns the one
    // event queue, so the input system sees events only through this hook;
    // libgui takes the same events as UI events (IPlatform::takeUiEvents).
    plat->setNativeEventHook([](const void* e) { InputSystem::get().processNativeEvent(e); });

    ProjectContext& project = runtime.project();
    project.saveAsLastProject();
    project::KnownProjects::touch(project.name, project.projectRoot);

    const auto cacheRoot = project.projectRoot / ".cache";
    CookService cookService(cacheRoot / "registry.db", project.projectRoot, project.assetsRoot, cacheRoot);
    cookService.setScenePacker(EntitySerde::scenePacker());   // WO-092

    int failures = 0;
    {
        LibguiEditor editor(runtime, plat->backendWindowHandle());
        if (!editor.init()) {
            runtime.shutdown();
            return 1;
        }
        editor.setRegistry(&runtime.assetLib());
        editor.setProjectRoot(project.projectRoot);
        editor.setCookService(&cookService);
        editor.setProject(project);
        cookService.start();

        if (smoke) failures = editor.runSmoke();
        else editor.run(frameLimit);

        editor.saveScene();
        project.saveAsLastProject();
        editor.shutdown();
    }
    runtime.shutdown();
    if (smoke)
        std::printf("%s (%d failure%s)\n", failures ? "FAILED" : "PASSED", failures, failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
