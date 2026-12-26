// The editor on libgui (WO-105): boot, pick a project, run. The ImGui
// editor's main.cpp, less ImGui.
//
//   editor <project-dir> [--frames N] [--smoke]   open that project
//   editor                                        the project hub first
#include "assets/cookers/cook_service.h"
#include "capi/eng_internal.h"   // the C worlds the renderer reads
#include "core/logger.h"
#include "core/os/os_system.h"
#include "editor/libgui/libgui_editor.h"
#include "editor/libgui/project_hub.h"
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
// File > Close Project: the editor again, with no project, so the hub. A new
// process rather than a second project in this one: the providers, kits and
// cook service are made once per project, and nothing of the first should
// outlive it. Not in this process's group (or job, on Windows), so it
// outlives this one.
static bool relaunchToHub() {
    namespace os = engine::os;
    os::SpawnOptions opt;
    opt.ownGroup = false;
    os::Child child;
    std::string why;
    if (os::spawnProcess(os::executablePath(), {}, opt, child, why)) return true;
    std::fprintf(stderr, "editor: could not start again for the hub: %s\n", why.c_str());
    return false;
}

// The renderer behind the contract (WO-099), reading the edited world through
// the C API, and Play's snapshot world while it lasts. Let go before the
// runtime shuts down: the renderer ends its reads of the world as it goes.
struct EditorRenderer {
    EngineRuntime& rt;
    EngWorld* world = nullptr;
    bool attach(std::string& why) {
        rt.setContractWorlds({[this](flecs::world& w) { return engInternalAcquireKitWorld(&rt, w); },
                              [](EngWorld* w) { engInternalReleaseKitWorld(w); }});
        world = engInternalAcquireKitWorld(&rt, rt.ctx().ecs);
        if (rt.attachContractRenderer(world, why)) return true;
        detach();
        return false;
    }
    void detach() {
        rt.detachContractRenderer();
        if (world) engInternalReleaseKitWorld(world);
        world = nullptr;
    }
    ~EditorRenderer() { detach(); }
};

int main(int argc, char** argv) {
    EngineConfig cfg;
    cfg.autoDetectProject = false;   // the hub decides, not the working directory
    // The menu bar takes the title bar's place; the window stays a real OS
    // window (runtime/platform/title_bar.h, editor/libgui/chrome.h).
    cfg.hideTitleBar = true;
    // Drawn by the renderer behind the contract: its views into editor
    // viewports, the editor's UI as UI lists over the windows.
    cfg.rendererContract = true;
    cfg.contractRenderer = engInternalGameRenderer();
    long frameLimit = 0;
    bool smoke = false;
    bool playOnStart = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--frames" && i + 1 < argc) frameLimit = std::strtol(argv[++i], nullptr, 10);
        else if (a == "--smoke") smoke = true;
        else if (a == "--play") playOnStart = true;   // with --frames: a timed run of Play
        else if (a == "--window" && i + 1 < argc)      // WxH in points: profile at a given size
            std::sscanf(argv[++i], "%dx%d", &cfg.width, &cfg.height);
        else if (std::filesystem::is_directory(a)) cfg.projectRoot = a;
    }
    const bool named = !cfg.projectRoot.empty();

    auto platform = makeDefaultPlatform();
    auto* plat = platform.get();
    EngineRuntime runtime;
    if (!runtime.init(cfg, std::move(platform)) || (named && !runtime.hasProject())) {
        std::fprintf(stderr, "editor: %s did not open as a project\n", cfg.projectRoot.string().c_str());
        return 1;
    }
    // The editor runs on a renderer with editor viewports and UI behind the
    // contract (CAP_EDITOR, CAP_UI): forward-bgfx in this build.
    if (runtime.rendererName() != "forward-bgfx" || !cfg.contractRenderer) {
        std::fprintf(stderr, "editor: the project's renderer is '%s'; the editor runs only on "
                     "'forward-bgfx' until a game needs another renderer (DR-0046)\n",
                     runtime.rendererName().c_str());
        runtime.shutdown();
        return 1;
    }
    EditorRenderer renderer{runtime};
    {
        std::string why;
        if (!renderer.attach(why)) {
            std::fprintf(stderr, "editor: the renderer could not start: %s\n", why.c_str());
            runtime.shutdown();
            return 1;
        }
    }
    // The game's input during Play. On SDL3 the platform's pump owns the one
    // event queue, so the input system sees events only through this hook;
    // libgui takes the same events as UI events (IPlatform::takeUiEvents).
    plat->setNativeEventHook([](const void* e) { InputSystem::get().processNativeEvent(e); });

    // No project named: the hub picks or makes one, on this window.
    if (!runtime.hasProject()) {
        const std::filesystem::path picked = edlg::runProjectHub(runtime);
        if (picked.empty()) {   // the window was closed from the hub
            renderer.detach();
            runtime.shutdown();
            return 0;
        }
        if (!runtime.openProject(picked)) {
            LOG_ERROR("Project", "Failed to open: %s", picked.string().c_str());
            renderer.detach();
            runtime.shutdown();
            return 1;
        }
        // The renderer was chosen at startup, with no project; the one opened
        // may name another, which this editor cannot draw on (as above).
        if (runtime.project().providers.renderer != runtime.rendererName()) {
            std::fprintf(stderr, "editor: %s chooses the renderer '%s'; the editor runs only on "
                         "'forward-bgfx' until a game needs another renderer (DR-0046)\n",
                         picked.string().c_str(), runtime.project().providers.renderer.c_str());
            renderer.detach();
            runtime.shutdown();
            return 1;
        }
        // Made again for the project: its graphics settings (the shadow map).
        renderer.detach();
        std::string why;
        if (!renderer.attach(why)) {
            std::fprintf(stderr, "editor: the renderer could not start: %s\n", why.c_str());
            runtime.shutdown();
            return 1;
        }
    }

    ProjectContext& project = runtime.project();
    project.saveAsLastProject();
    project::KnownProjects::touch(project.name, project.projectRoot);

    const auto cacheRoot = project.projectRoot / ".cache";
    CookService cookService(cacheRoot / "registry.db", project.projectRoot, project.assetsRoot, cacheRoot);
    cookService.setScenePacker(EntitySerde::scenePacker());   // WO-092

    int failures = 0;
    bool toHub = false;
    {
        LibguiEditor editor(runtime, plat->backendWindowHandle());
        if (!editor.init()) {
            editor.shutdown();
            renderer.detach();
            runtime.shutdown();
            return 1;
        }
        editor.setRegistry(&runtime.assetLib());
        editor.setProjectRoot(project.projectRoot);
        editor.setCookService(&cookService);
        editor.setProject(project);
        cookService.start();

        editor.setPlayOnStart(playOnStart);
        if (smoke) failures = editor.runSmoke();
        else editor.run(frameLimit);

        editor.saveScene();
        project.saveAsLastProject();
        toHub = editor.closeProjectAsked() && !smoke;
        editor.shutdown();
    }
    cookService.stop();   // its cooks read through the mount runtime.shutdown() lets go of
    renderer.detach();
    runtime.shutdown();
    if (toHub && !relaunchToHub()) return 1;
    if (smoke)
        std::printf("%s (%d failure%s)\n", failures ? "FAILED" : "PASSED", failures, failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
