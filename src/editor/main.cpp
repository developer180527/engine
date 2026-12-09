#include "runtime/runtime.h"
#include "runtime/platform/platform.h"
#include "runtime/input/input_system.h"
#include "editor/editor_app.h"
#include "editor/project_hub.h"
#include "editor/editor_theme.h"
#include "editor/imgui/imgui_bgfx.h"
#include "project/project_context.h"
#include "assets/cookers/cook_service.h"
#include "scene/entity_serializer.h"   // EntitySerde::scenePacker
#include "core/logger.h"
#include <assetlib/asset_registry.h>
#include <cstdio>

int main(int argc, char** argv) {
    // Boot flow:
    //   editor <project-dir>  → open that project directly (CI / scripts)
    //   editor                → projectless boot, show the project hub first
    EngineConfig cfg;
    cfg.autoDetectProject = false; // the hub decides, not the cwd
    // The editor draws over the title bar: the menu bar takes those pixels and
    // the window stays a real OS window (resize, snap, minimise, maximise and
    // the window buttons all keep working). See runtime/platform/title_bar.h —
    // this is deliberately NOT an undecorated window.
    cfg.hideTitleBar = true;
    // The ImGui pass draws from bgfx's transient pools every frame: 64 KB of
    // vertices and 12 KB of indices on the default layout (measured 2026-12-02,
    // WO-062). A floor at about sixteen times that keeps busy panels from
    // growing the pool; it grows past this on demand anyway.
    cfg.transientVbReserve = 1u << 20;
    cfg.transientIbReserve = 256u << 10;
    if (argc > 1 && std::filesystem::is_directory(argv[1])) {
        cfg.projectRoot = argv[1];
        LOG_INFO("Project", "Opening from argument: %s", argv[1]);
    }
    // --frames N: run N frames then exit cleanly, so the frame-time report the
    // runtime prints at shutdown covers a fixed, repeatable window.
    long frameLimit = 0;
    // --smoke: a scripted Play / Stop / detached-panel session that exits
    // non-zero if any step fails (EditorApp::runSmoke, WO-102).
    bool smoke = false;
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--frames" && i + 1 < argc)
            frameLimit = std::strtol(argv[++i], nullptr, 10);
        else if (std::string(argv[i]) == "--smoke")
            smoke = true;
    }

    // The editor creates the platform explicitly (rather than letting
    // EngineRuntime default it) because it needs the window handle for the
    // ImGui backend and its own window ops; the runtime owns the lifetime.
    // makeDefaultPlatform() resolves ENGINE_WINDOW_BACKEND, so the editor
    // names no windowing library — the handle stays opaque from here on.
    auto  platform = makeDefaultPlatform();
    auto* plat     = platform.get();
    EngineRuntime runtime;
    if (!runtime.init(cfg, std::move(platform)))
        return 1;
    // ImGui's backend draws through bgfx, so the editor needs the bgfx
    // renderer; on another one bgfx has no device and the first draw crashes.
    // Refused by name until a renderer offers the `ui` part (WO-100, WO-150).
    if (runtime.rendererName() != "forward-bgfx") {
        std::fprintf(stderr, "editor: the project's renderer is '%s'; the editor runs only on "
                     "'forward-bgfx' until that renderer offers the editor's UI (WO-150)\n",
                     runtime.rendererName().c_str());
        runtime.shutdown();
        return 1;
    }

    // ImGui comes up before either the hub or the editor draws.
    imguiInit(plat->backendWindowHandle(), 16.0f);

    // Fan the platform's native events out to everyone who needs to SEE them.
    // On SDL3 there is one process-wide queue owned by the platform pump, so
    // without this the editor renders but gets no keyboard, mouse or text.
    // No-op on GLFW, which dispatches through per-window callbacks.
    plat->setNativeEventHook([](const void* e) {
        imguiProcessNativeEvent(e);
        InputSystem::get().processNativeEvent(e);
    });
    applyEditorTheme();

    // ── Project hub — pick or create a project before the editor loads ──
    if (!runtime.hasProject()) {
        ProjectHub hub;
        auto picked = hub.run(runtime);
        if (picked.empty()) {      // window closed from the hub — clean exit
            imguiShutdown();
            runtime.shutdown();
            return 0;
        }
        if (!runtime.openProject(picked)) {
            LOG_ERROR("Project", "Failed to open: %s", picked.string().c_str());
            imguiShutdown();
            runtime.shutdown();
            return 1;
        }
        // The renderer was chosen at startup, with no project; the one opened
        // may name another, which this editor cannot draw on (as above).
        if (runtime.project().providers.renderer != runtime.rendererName()) {
            std::fprintf(stderr, "editor: %s chooses the renderer '%s'; the editor runs only on "
                         "'forward-bgfx' until that renderer offers the editor's UI (WO-150)\n",
                         picked.string().c_str(), runtime.project().providers.renderer.c_str());
            imguiShutdown();
            runtime.shutdown();
            return 1;
        }
    }

    ProjectContext& project = runtime.project();
    project.saveAsLastProject();
    project::KnownProjects::touch(project.name, project.projectRoot);

    // Cook service runs in background — editor is already live.
    // Dev-time tooling, so it lives with the editor, not the runtime.
    auto cacheRoot = project.projectRoot / ".cache";
    CookService cookService(cacheRoot / "registry.db", project.projectRoot,
                            project.assetsRoot, cacheRoot);
    cookService.setScenePacker(EntitySerde::scenePacker());   // WO-092

    EditorApp editor(runtime, plat->backendWindowHandle());
    editor.init();
    editor.setRegistry(&runtime.assetLib());
    editor.setProjectRoot(project.projectRoot);
    editor.setCookService(&cookService);
    editor.setProject(project);

    cookService.start(); // background thread — doesn't block

    int smokeFailures = 0;
    if (smoke) smokeFailures = editor.runSmoke();
    else       editor.run(frameLimit);

    editor.saveScene();
    project.saveAsLastProject();
    editor.shutdown();
    runtime.shutdown();
    if (smoke)
        std::printf("%s (%d failure%s)\n", smokeFailures ? "FAILED" : "PASSED",
                    smokeFailures, smokeFailures == 1 ? "" : "s");
    return smokeFailures ? 1 : 0;
}
