// ── engine_host — hot-reload dev runner ─────────────────────────────────────
//
//   engine_host <project-dir> [dev-module.dylib]
//
// Runs a project like a shipped game (window, scene, stock plugins,
// simulation from boot). The project's manifest kits load automatically — the
// runtime dlopens them at simulation start and hot-reloads them on change. An
// OPTIONAL extra module path on the command line is the one you're actively
// developing: loaded the same way and watched here. World state survives every
// reload — entities, components, physics bodies, assets all live host-side; a
// module is pure logic (see include/engine/game_module.h for the rules).
//
// Reload loop:  edit C++  →  rebuild the module target  →  host picks it up
// in ~a second, calling onSimulationStart on the fresh code with the SAME
// running world.
#include "cli_args.h"
#include <engine/engine.h>
#include <engine/input.h>
#include "scene/scene_serializer.h"
#include "runtime/services/async_loader.h"
#include "runtime/services/scene_assets_host.h"
#include "runtime/module_loader.h"   // shared dlopen + gauntlet (also used by KitHost)
#include "core/profiler.h"           // periodic frame-profile dump (dev runner)
#include "runtime/frame_stats_channel.h"  // frame-time distribution + CSV
#include "render/render_pipeline.h"      // IRenderPipeline::submitStats — the
#include "stdout_live.h"
                                        // runtime now hands out IRenderer, whose
                                        // pipeline() returns this incomplete type
#include "render/render_stats_channel.h"  // GPU handle churn + VRAM budget
#include "core/memory/mem.h"         // periodic tagged-heap dump
#include "render/diag/resource_census.h"   // WHERE the VRAM went
#include "render/diag/diag_report.h"

#include <cstdio>
#include <cstdlib>   // strtol — --frames
#include <cstring>
#include <filesystem>
#include <string>

#include "plugins/stock_plugins.h"
#include "capi/eng_internal.h"

namespace fs = std::filesystem;

// ── Dev module ───────────────────────────────────────────────────────────────
// The one module passed on the command line — the thing under active edit.
// Project kits go through the runtime's KitHost; this is the host's own
// hot-reload of a single extra module, built on the same shared loader. A full
// reload stops+detaches the old code, swaps libraries, then attaches+starts the
// new code against the SAME world (module state is rebuilt by onSimulationStart;
// component state persists untouched).
class DevModule {
public:
    bool load(const fs::path& sourcePath) {
        if (!m_lib.load(sourcePath)) return false;
        m_plugin = m_lib.plugin();
        return true;
    }

    bool reload(const fs::path& sourcePath, EngineRuntime& engine) {
        if (m_plugin) {
            if (engine.simulating()) m_plugin->onSimulationStop();
            m_plugin->onDetach();
            engine.plugins().remove(m_plugin.get());
            m_plugin.reset();        // host-side adapter — safe anywhere
        }
        m_lib.unload();              // destroys the table, then dlcloses

        if (!load(sourcePath)) return false;
        engine.plugins().add(m_plugin);
        m_plugin->onAttach(engine.ctx());
        if (engine.simulating())
            m_plugin->onSimulationStart(engine.simWorld());
        LOG_SUCCESS("Host", "Reloaded: %s %s",
                    m_plugin->name(), m_plugin->version());
        return true;
    }

    // Tear down the plugin while the module code is still loaded — the adapter
    // shared_ptr must be released before unload() (the table dies there).
    void shutdown(EngineRuntime& engine) {
        if (m_plugin) {
            if (engine.simulating()) m_plugin->onSimulationStop();
            m_plugin->onDetach();
            engine.plugins().remove(m_plugin.get());
            m_plugin.reset();
        }
        m_lib.unload();
    }

    std::shared_ptr<IEnginePlugin> plugin() const { return m_plugin; }

private:
    modload::ModuleLibrary         m_lib;
    std::shared_ptr<IEnginePlugin> m_plugin;   // host-side adapter
};

static int toolMain(int argc, char** argv) {
    // Dev tool: line-buffer stdout so logs stream to pipes/files live.
    stdoutLive();
    static const char* kUsage =
            "usage: engine_host <project-dir> [dev-module.dylib]\n"
            "       [--record-input <file.irec>]\n"
            "       [--frames N]            exit after N frames\n"
            "       [--hdr]                 extended-range output (colour stage C)\n"
            "       [--frame-csv <file>]    per-frame timings for plotting\n"
            "       [-h, --help]            this text\n"
            "exit: 0 ran, 1 it could not start or an output file could not be\n"
            "written, 2 usage error or no project\n";
    // Every argument is checked before the window opens. `--help` used to be
    // taken as the project directory — the host opened a window and scaffolded
    // a project called "--help" — and unknown options were ignored (WO-063).
    for (int i = 1; i < argc; ++i)
        if (!std::strcmp(argv[i], "--help") || !std::strcmp(argv[i], "-h")) {
            std::fputs(kUsage, stdout);
            return 0;
        }
    if (argc < 2 || argv[1][0] == '-') {
        if (argc >= 2) std::fprintf(stderr, "engine_host: unknown option '%s' (the project directory comes first)\n", argv[1]);
        std::fputs(kUsage, stderr);
        return 2;
    }
    const fs::path projectDir = argv[1];
    // Optional: --record-input <file.irec> — tee accepted input + tick marks
    // for the determinism/replay harness (see input_manager.h Recording).
    fs::path recordPath;
    // Profiling-run knobs: --frames N exits after N frames so a measurement is
    // scriptable (no human closing a window at an arbitrary moment), and
    // --frame-csv writes the raw per-frame timings for offline plotting.
    long     frameLimit = 0;      // 0 = run until the window closes
    fs::path frameCsv;
    // --hdr: extended-range output (colour stage C). Off unless asked, and
    // asking is not getting — the platform and backend both have to agree.
    bool     hdrOutput = false;
    for (int i = 2; i < argc; ++i) {
        const std::string a = argv[i];
        const bool hasValue = i + 1 < argc;
        if      (a == "--record-input" && hasValue) recordPath = argv[++i];
        else if (a == "--frames"       && hasValue) {
            if (!cliParseCount(argv[++i], kCliMaxFrames, &frameLimit)) {
                std::fprintf(stderr, "engine_host: --frames needs a whole number from 1 to %ld, not '%s'\n",
                             kCliMaxFrames, argv[i]);
                return 2;
            }
        }
        else if (a == "--hdr")                      hdrOutput  = true;
        else if (a == "--frame-csv"    && hasValue) frameCsv   = argv[++i];
        else if (a == "--record-input" || a == "--frames" || a == "--frame-csv") {
            std::fprintf(stderr, "engine_host: missing value for '%s'\n%s", a.c_str(), kUsage);
            return 2;
        }
        else if (a[0] == '-') {
            std::fprintf(stderr, "engine_host: unknown option '%s'\n%s", a.c_str(), kUsage);
            return 2;
        }
        else if (i != 2) {   // only argv[2] may be the dev module
            std::fprintf(stderr, "engine_host: unexpected argument '%s'\n%s", a.c_str(), kUsage);
            return 2;
        }
    }
    // argv[2] is the optional dev module ONLY if it isn't a --flag.
    const bool     hasDevModule = argc >= 3 && argv[2][0] != '-';
    const fs::path modulePath  = hasDevModule ? fs::absolute(argv[2]) : fs::path{};
    if (hasDevModule && !fs::exists(modulePath)) {
        std::fprintf(stderr, "engine_host: module not found: %s\n",
                     modulePath.string().c_str());
        return 2;
    }

    EngineConfig cfg;
    cfg.projectRoot  = projectDir;
    cfg.defaultScene = false;
    cfg.hdrOutput    = hdrOutput;
    // The game's frame behind EngRendererProvider (WO-099), as engine_player's:
    // made over the world once the simulation runs, below.
    cfg.rendererContract = true;
    cfg.contractRenderer = engInternalGameRenderer();
    auto  platform = makeDefaultPlatform();
    auto* plat     = platform.get();
    EngineRuntime engine;
    if (!engine.init(cfg, std::move(platform))) {
        if (!engine.bootError().empty())
            std::fprintf(stderr, "engine_host: %s\n", engine.bootError().c_str());
        return 1;
    }
    if (!engine.hasProject()) {
        std::fprintf(stderr, "engine_host: no project at %s\n",
                     projectDir.string().c_str());
        return 2;
    }

    // Host-side input — what game modules and Lua reach through the C API /
    // ScriptHost. Default WASD bindings match the editor's.
    InputSystem::get().init(plat->backendWindowHandle());   // both backends (BUG-0260)
    plat->setNativeEventHook([](const void* ev) { InputSystem::get().processNativeEvent(ev); });
    // (Legacy InputMap axis bindings removed: gameplay reads ACTIONS from
    // the project's input.json — see docs/guides/engine-api.md. InputSystem remains
    // for editor/meta polling only.)

    // Providers first (by NAME from project.json's "providers" block, refused
    // by name if unknown — see stock_plugins.h); broadcast order puts game
    // logic after scripts.
    if (!addProviders(engine)) {
        std::fprintf(stderr, "engine_host: %s\n", engine.bootError().c_str());
        return 2;
    }

    // Optional dev module joins the registry before attach so it shares the
    // lifecycle with stock plugins. The watcher baseline is captured HERE — at
    // load time — so a rebuild that lands while the engine is still booting is
    // detected, not silently adopted as the baseline. (Project kits load later,
    // inside startSimulation, via the runtime's KitHost.)
    DevModule game;
    std::unique_ptr<modload::ModuleWatcher> watcher;
    if (hasDevModule) {
        if (!game.load(modulePath)) return 1;
        watcher = std::make_unique<modload::ModuleWatcher>(modulePath);
        engine.plugins().add(game.plugin());
    }
    engInternalHostLua(&engine);   // `eng`, the C API, in the project's scripts
    engine.attachPlugins();

    // Load the project's entry scene (async meshes drain in the frame loop).
    auto& ctx = engine.ctx();
    AssetStorage storage{ctx.assets, ctx.textures, ctx.materials,
                         ctx.skeletons, ctx.clips};
    AsyncLoader loader;
    loader.setRegistry(&engine.assetLib());
    loader.setProjectRoot(engine.project().projectRoot);
    SceneSerializer::loadAsync(
        engine.project().projectRoot / engine.project().lastScene,
        ctx.ecs, storage, sceneAssetsFor(ctx.assetService, &loader),
        ctx.primitives, engine.project().projectRoot, &engine.assetLib(),
        &engine.clipLibrary());

    // An output asked for and not written is a failed run, not a quiet one
    // (WO-107): exit 1, naming the file.
    if (!recordPath.empty() && !engine.inputManager().startRecording(recordPath)) {
        std::fprintf(stderr, "engine_host: --record-input: cannot write %s\n", recordPath.string().c_str());
        engine.shutdown();
        return 1;
    }
    engine.startSimulation(); // in-place: boot = play
    // The renderer reads the world through the C API: a C world over the one
    // being played (in place, so the same world for the whole run), held
    // until after shutdown, as a kit holds its own.
    EngWorld* contractWorld = nullptr;
    if (engine.contractRendererPending()) {
        contractWorld = engInternalAcquireKitWorld(&engine, engine.simWorld());
        std::string why;
        if (!engine.attachContractRenderer(contractWorld, why)) {
            std::fprintf(stderr, "engine_host: the renderer could not start: %s\n", why.c_str());
            engine.stopSimulation();
            if (hasDevModule) game.shutdown(engine);
            engine.shutdown();
            engInternalReleaseKitWorld(contractWorld);
            return 1;
        }
    }

    // Explicit loop rather than engine.run() so --frames can stop it: a
    // measurement whose length depends on when someone closes a window is not
    // a measurement.
    // GPU-side truth: draw calls, VRAM, and — the reason it exists — whether
    // live bgfx handle counts MOVE between frames. A steady scene should
    // create and destroy nothing while the camera merely moves; anything else
    // is the "unreasonable GPU allocations" that a platform profiler can only
    // hint at, because it sees Metal objects and not which system made them.
    RenderStatsChannel renderStats;
    prof::Profiler::get().addChannel(&renderStats);

    long  profFrame = 0;
    float dt = 0.0f;
    while (engine.frameBegin(dt)) {
        InputSystem::get().processEvents();
        loader.drainOne(storage);
        if (watcher && watcher->changed(dt))
            game.reload(modulePath, engine);
        // Unseen: the simulation goes on, nothing is drawn (DR-0040).
        const bool present = engine.canPresent();
        if (present) engine.tick(dt);
        else         engine.tickNoRender(dt);
        // Dev runner: dump the frame profile every ~5s so windowed runs (the
        // only place GPU/present cost is real) leave numbers in the log.
        // Counted in every build: --frames stops on it (it never did without ENGINE_PROFILE).
        ++profFrame;
        if (ENGINE_PROFILE && profFrame % 300 == 0) {
            prof::Profiler::get().timer().logLastFrame("engine_host frame");
            mem::logStats("engine_host");   // tagged heaps + map-event total
            if (engine.inputLatency())
                engine.inputLatency()->logLastFrame("engine_host");
            if (engine.frameStats())
                engine.frameStats()->logSummary("engine_host");
            // WHERE the VRAM went, not just how much. bgfx reports a texture
            // TOTAL; this attributes it per resource and per owning asset, which
            // is the difference between "100 MB of textures" and a decision.
            const auto cen = rdiag::census(engine.assetService().textureCache());
            rdiag::printCensus(cen, "engine_host textures");
            rdiag::printOwnerCosts(rdiag::byOwner(cen));
            if (const auto* pipe = engine.renderer().pipeline())
                rdiag::printSubmitStats(pipe->submitStats(), "engine_host");
            // LOD is the one render feature whose job is to be invisible, so the
            // only way to tell a working chain from an inert one is the per-level
            // count. Silent when the scene has no LOD chains at all — printing
            // four zeros every 300 frames would train everyone to ignore it.
            if (const auto lod = engine.renderer().lodCensus(); !lod.empty()) {
                std::printf("[LOD] engine_host — levels");
                for (uint32_t i = 0; i < rworld::kMaxLodLevels; ++i)
                    std::printf("  L%u %u", i, lod.level[i]);
                if (lod.trisFull)
                    std::printf("   tris %llu of %llu (%.1f%% saved)",
                                (unsigned long long)lod.trisDrawn,
                                (unsigned long long)lod.trisFull,
                                100.0 * (1.0 - (double)lod.trisDrawn
                                                / (double)lod.trisFull));
                if (lod.broken)
                    std::printf("   BROKEN %u (fell back to a finer level)",
                                lod.broken);
                std::printf("\n");
            }
            renderStats.report("engine_host");
        }
        engine.frameEnd(present);
        if (frameLimit > 0 && profFrame >= frameLimit) break;
    }
    renderStats.report("engine_host final");
    prof::Profiler::get().removeChannel(&renderStats);
    // Written before shutdown, which is where the distribution report prints.
    int exitCode = 0;
    if (!frameCsv.empty() && engine.frameStats()) {
        if (engine.frameStats()->writeCsv(frameCsv.string()))
            std::printf("[FrameStats] wrote %s\n", frameCsv.string().c_str());
        else {
            std::fprintf(stderr, "engine_host: --frame-csv: cannot write %s\n",
                         frameCsv.string().c_str());
            exitCode = 1;
        }
    }
    if (!recordPath.empty() && !engine.inputManager().stopRecording()) {
        std::fprintf(stderr, "engine_host: --record-input: %s is incomplete (a write failed)\n",
                     recordPath.string().c_str());
        exitCode = 1;
    }

    // Order matters: the dev plugin must be fully released (its deleter lives
    // in the dylib) before the library unloads, and both before the runtime
    // tears down the world the module may still reference. stopSimulation also
    // unloads the project's kits (KitHost) after broadcasting onSimulationStop.
    engine.stopSimulation();  // broadcasts onSimulationStop to ALL plugins
    if (hasDevModule) game.shutdown(engine);  // detach + release + dlclose
    engine.shutdown();        // stock plugins detach, world/devices die
    engInternalReleaseKitWorld(contractWorld);   // the renderer that read it is gone
    return exitCode;
}

int main(int argc, char** argv) {
    return cliGuardedMain("engine_host", 1, [&] { return toolMain(argc, argv); });
}
