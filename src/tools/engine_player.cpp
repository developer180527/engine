// ── engine_player — the shipped-game runtime ─────────────────────────────────
//
//   engine_player [project-dir]        (default: auto-detect from cwd)
//   engine_player --list-providers [--json]   the providers this build has
//   engine_player [project-dir] --headless --frames N   no window: a smoke run
//                  ... --fixed-step   each frame one 1/60 s step: N/60 s of game
//   engine_player --conformance <kind> [--mutate]   only in players CI builds to
//                                    test (ENGINE_PLAYER_CONFORMANCE, WO-093)
//
// What a PLAYER ships and engine_host doesn't: nothing. What engine_host
// carries and this deliberately does not: dev-module hot-reload + watching,
// --record-input, periodic profiler/heap dumps, and the source-import scene
// path. A shipped game is COOKED — this binary loads binary scenes through
// SceneService and streams cooked meshes through AssetService; it never
// parses FBX/glTF source (see assets/cookers/problems.md, "Runtime
// Philosophy"). If the cooked scene is missing, it says so and points at
// engine_build rather than silently falling back to importers.
//
// Built with ENGINE_WITH_SOURCE_IMPORTERS=OFF this links no Assimp at all.
//
// It runs on the engine's C API (include/eng/, WO-070): engCreateEngine,
// engCreateWindow and engRun, or engStep for the measured loop. What it still
// takes from inside the engine is development-side measurement and posture
// (the render stats channel, quietForShipping, finding a project), which the
// C API does not offer yet.
#include "cli_args.h"
#include <eng/engine.h>
#include "stdout_live.h"

#include <cstdio>
#include <cstdlib>   // strtol — --frames
#include <filesystem>
#include <string>

#include "core/logger.h"                    // quietForShipping
#include "core/os/os_system.h"               // executablePath: content beside the game
#include "project/project_context.h"       // finding the project from the cwd
#include "render/render_stats_channel.h"   // --gpu-stats (measure on target)
#include "plugins/stock_plugins.h"          // --list-providers
#if ENGINE_PLAYER_CONFORMANCE
#include "tools/player_conformance.h"       // --conformance (WO-093)
#endif

namespace fs = std::filesystem;

static int toolMain(int argc, char** argv) {
    stdoutLive();   // logs stream live to pipes/files

    // Diagnostic flags. A shipped player needs these because the numbers that
    // matter are the ones measured ON THE TARGET MACHINE — the whole point of
    // the low-spec box is that our development Mac cannot answer for it. They
    // cost nothing when unused: --gpu-stats reads counters bgfx already keeps,
    // and neither changes the default shipping posture.
    long frameLimit = 0;      // --frames N: stop after N frames (repeatable)
    bool gpuStats   = false;  // --gpu-stats: VRAM / draws / handle churn
    const char* budgetTier = nullptr;   // --budget low|mid|high: PASS/OVER
    bool headless   = false;  // --headless: no window; with --frames, a smoke run (WO-088)
    bool fixedStep  = false;  // --fixed-step: headless, one 1/60 s step per frame (repeatable runs)
    std::string projectArg;
    static const char* kUsage =
        "usage: engine_player [project-dir] [options]\n"
        "\n"
        "Runs a project's cooked main scene. With no project-dir, the project is\n"
        "found by searching up from the current directory.\n"
        "\n"
        "  --frames N                 stop after N frames\n"
        "  --headless                 no window (needs --frames; a smoke run)\n"
        "  --fixed-step               with --headless: one 1/60 s step per frame\n"
        "  --gpu-stats                VRAM, draws and handle churn at exit\n"
        "  --budget low|mid|high      --gpu-stats, judged against a tier\n"
        "  --list-providers [--json]  the providers this build has, then exit\n"
        "  --conformance <kind> [--mutate]  (test players only) run a kind's suite\n"
        "  -h, --help                 this text\n"
        "\n"
        "exit: 0 ran, 1 it stopped with an error while running, 2 no project or usage\n"
        "error, 3 the project could not start (a provider, an extension or a kit\n"
        "refused, or no cooked scene), 4 --budget judged it over\n";
    // Every argument is checked BEFORE the engine starts. --help used to be
    // ignored and the game ran; an unknown option was ignored too (WO-063).
    // macOS may hand an app launched from Finder a -psn_<serial> argument; that
    // one is the OS's, not a typo, and is skipped.
    {
        static const char* kFlags[]  = {"--gpu-stats", "--headless", "--fixed-step",
                                        "--list-providers", "--json", "--mutate"};
        static const char* kValued[] = {"--frames", "--budget", "--conformance"};
        std::string positional;
        for (int i = 1; i < argc; ++i) {
            const std::string a = argv[i];
            if (a == "--help" || a == "-h") { std::fputs(kUsage, stdout); return 0; }
            if (a.rfind("-psn_", 0) == 0) continue;
            bool ok = false;
            for (const char* f : kFlags) ok |= a == f;
            for (const char* f : kValued)
                if (a == f) {
                    if (i + 1 >= argc) {
                        std::fprintf(stderr, "engine_player: missing value for '%s'\n%s", a.c_str(), kUsage);
                        return 2;
                    }
                    ++i; ok = true;
                }
            if (ok) continue;
            if (!a.empty() && a[0] == '-') {
                std::fprintf(stderr, "engine_player: unknown option '%s'\n%s", a.c_str(), kUsage);
                return 2;
            }
            if (!positional.empty()) {
                std::fprintf(stderr, "engine_player: unexpected argument '%s'\n%s", a.c_str(), kUsage);
                return 2;
            }
            positional = a;
        }
    }
    // --list-providers [--json]: the providers this build has, by kind, and
    // nothing else (WO-076). No project, no window.
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) != "--list-providers") continue;
        bool json = false;
        for (int k = 1; k < argc; ++k) json |= std::string(argv[k]) == "--json";
        providers::Registry r;
        registerStockProviders(r);
        std::fputs((json ? r.describeJson() + "\n" : r.describe()).c_str(), stdout);
        return 0;
    }
    // --conformance <kind> [--mutate]: the kind's suite against the provider
    // this player linked, then exit. No project, no window. A game's player
    // has no such flag (WO-093).
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) != "--conformance") continue;
#if ENGINE_PLAYER_CONFORMANCE
        bool mutate = false;
        for (int k = 1; k < argc; ++k) mutate |= std::string(argv[k]) == "--mutate";
        return runPlayerConformance(i + 1 < argc ? argv[i + 1] : "", mutate);
#else
        std::fprintf(stderr, "engine_player: --conformance is only in players built to test "
                             "(engine_build --conformance)\n");
        return 2;
#endif
    }
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--frames" && i + 1 < argc) {
            if (!cliParseCount(argv[++i], kCliMaxFrames, &frameLimit)) {
                std::fprintf(stderr, "engine_player: --frames needs a whole number from 1 to %ld, not '%s'\n",
                             kCliMaxFrames, argv[i]);
                return 2;
            }
        }
        else if (a == "--gpu-stats")          gpuStats   = true;
        else if (a == "--budget" && i + 1 < argc) { budgetTier = argv[++i]; gpuStats = true; }
        else if (a == "--headless")           headless   = true;
        else if (a == "--fixed-step")         fixedStep  = true;
        else if (projectArg.empty() && a[0] != '-') projectArg = a;
    }

    // The project: as given; else the content a packaged game carries beside
    // its executable (engine_build's layouts, WO-127: Contents/Resources in a
    // macOS app, content/ in a folder), so a double-click or a launcher that
    // starts the game from "/" finds it; else found from the working directory.
    // The engine itself takes an explicit path (eng_engine.h); finding one is
    // this program's job.
    if (projectArg.empty()) {
        const fs::path exeDir = engine::os::executablePath().parent_path();
        for (const fs::path& c : {exeDir / ".." / "Resources", exeDir / "content"}) {
            std::error_code ec;
            if (!exeDir.empty() && fs::is_regular_file(c / "project.json", ec)) {
                projectArg = fs::weakly_canonical(c, ec).string();
                break;
            }
        }
    }
    if (projectArg.empty()) {
        const ProjectContext found = ProjectContext::autoDetect();
        if (!found.projectRoot.empty()) projectArg = found.projectRoot.string();
    }
    if (projectArg.empty()) {
        std::fprintf(stderr, "engine_player: no project.json found (run from a project directory "
                             "or pass one)\n");
        return 2;
    }

    // Engine chatter off, warnings and errors kept, the GAME's own categories
    // untouched — a released build should not print engine internals into the
    // player's log, but a game that uses our logger as its logger must keep
    // working. Set before the engine starts so boot logging is covered too.
    elog::quietForShipping();

    // Through the engine's C API (WO-070, DR-0028): the project's cooked main
    // scene, its providers by name from project.json, kits loaded in place (no
    // hot reload in a player), simulation started: what this file did by hand
    // before. A missing project or cooked scene is refused by name.
    EngEngineDesc desc = ENG_INIT(EngEngineDesc);
    desc.api_version  = ENG_API_VERSION;
    desc.app_name     = "engine_player";
    desc.project_path = projectArg.c_str();
    EngEngine* engine = nullptr;
    if (EngResult r = engCreateEngine(&desc, &engine); r != ENG_OK) {
        const std::string why = engGetLastErrorMessage();
        std::fprintf(stderr, "engine_player: %s\n", why.c_str());
        if (why.find("project.json") != std::string::npos) return 2;   // as before: no project
        return 3;                                                      // as before: no cooked scene
    }
    // --headless: no window, so the engine starts with no display. A packaged
    // game whose renderer draws is refused then, by name; one built with no
    // renderer (a server's choices) runs. CI runs packaged players this way,
    // having no display (WO-088). It needs --frames, or it would run forever.
    if (headless) {
        if (frameLimit <= 0) {
            std::fprintf(stderr, "engine_player: --headless needs --frames N\n");
            engDestroyEngine(engine);
            return 2;
        }
        // --fixed-step: each frame one simulation step of 1/60 s, whatever the
        // wall clock says. Headless frames run as fast as the machine goes, so
        // stepped by the clock N frames are a few seconds of game at most, and
        // a different few each run.
        long frame = 0;
        while (engIsRunning(engine) && frame < frameLimit) {
            const EngResult stepped = fixedStep ? engStepWithDelta(engine, 1.0 / 60.0, nullptr) : engStep(engine, nullptr);
            if (stepped != ENG_OK) {
                std::fprintf(stderr, "engine_player: %s\n", engGetLastErrorMessage());
                engDestroyEngine(engine);
                // The first step starts the engine: whatever refuses it (a kit,
                // BUG-0177; a provider or an extension, WO-107) is the project
                // not starting, as with the window, and the usage says 3.
                return frame == 0 ? 3 : 1;
            }
            ++frame;
        }
        std::printf("engine_player: %ld frames headless%s, no errors\n", frame, fixedStep ? " (fixed steps)" : "");
        engDestroyEngine(engine);
        return 0;
    }
    EngWindowDesc wd = ENG_INIT(EngWindowDesc);   // the project's name, 1280x720, windowed
    EngWindow window = 0;
    if (engCreateWindow(engine, &wd, &window) != ENG_OK) {
        std::fprintf(stderr, "engine_player: %s\n", engGetLastErrorMessage());
        engDestroyEngine(engine);
        return 3;
    }

    int exitCode = 0;
    if (!gpuStats && frameLimit <= 0) {
        // The normal shipping loop: pump, step, until the window closes.
        if (engRun(engine, nullptr, nullptr) != ENG_OK) {
            std::fprintf(stderr, "engine_player: %s\n", engGetLastErrorMessage());
            exitCode = 1;
        }
    } else {
        // Measurement loop. Explicit rather than engRun so --frames can
        // bound it: a number whose sample length depends on when someone
        // closed the window is not a measurement.
        RenderStatsChannel stats;
        long frame = 0;
        while (engIsRunning(engine)) {
            engPumpEvents(engine);
            if (engStep(engine, nullptr) != ENG_OK) {
                std::fprintf(stderr, "engine_player: %s\n", engGetLastErrorMessage());
                exitCode = 1;
                break;
            }
            // Driven directly, not through the profiler hub: the shipping
            // posture leaves the profiler disabled, and this must work
            // regardless of that.
            if (gpuStats) stats.endFrame();
            if (frameLimit > 0 && ++frame >= frameLimit) break;
        }
        if (gpuStats) stats.report("engine_player (SHIPPED path)");
        // --budget turns the measurement into a verdict against real target
        // hardware. Non-zero exit on OVER, so it can gate a build step or run
        // on the low-spec machine itself and fail loudly there.
        if (budgetTier && exitCode == 0) {
            const auto report = rdiag::evaluate(stats.stats(),
                                                rdiag::parseTier(budgetTier));
            rdiag::printBudget(report);
            if (!report.pass) exitCode = 4;
        }
    }

    engDestroyEngine(engine);
    return exitCode;
}

int main(int argc, char** argv) {
    return cliGuardedMain("engine_player", 3, [&] { return toolMain(argc, argv); });
}
