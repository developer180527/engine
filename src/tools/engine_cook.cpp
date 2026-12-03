// engine_cook — cook a project's assets from the command line, no editor.
//
//   engine_cook [project-dir] [--all] [--gc | --gc-prune]
//
// By DEFAULT cooks the scene closure: only the meshes the project's .scene
// files reference (and their textures), not every asset sitting in assets/.
// This is on-demand cooking — a 3-mesh scene no longer melts the machine
// cooking a 637-asset kit. Pass --all to cook the whole registry (the old
// behavior, for a full content bake / CI).
//
// Scans <project>/assets, cooks anything new or stale into <project>/.cache,
// and cooks scene JSON to binary. Exit codes:
//   0  everything cooked (or already up to date)
//   1  one or more assets failed to cook
//   2  no project found, or a usage error (an unknown option, a project-dir
//      that is not a directory). Nothing is cooked.
#include "cli_args.h"
#include "assets/cookers/cook_service.h"
#include "scene/entity_serializer.h"   // EntitySerde::scenePacker
#include "project/project_context.h"
#include "core/logger.h"
#include "stdout_live.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>

static const char* kUsage =
    "usage: engine_cook [project-dir] [--all] [--gc | --gc-prune]\n"
    "\n"
    "Cooks a project's assets into <project>/.cache. With no project-dir, the\n"
    "project is found by searching up from the current directory.\n"
    "\n"
    "  (default)    cook the scene closure: what the project's scenes reference\n"
    "  --all        cook every asset in the registry (a full content bake / CI)\n"
    "  --gc         report cooked files nothing references any more\n"
    "  --gc-prune   ...and delete them\n"
    "  -h, --help   this text\n"
    "\n"
    "exit: 0 cooked or up to date, 1 an asset failed, 2 no project or usage error\n";

static int toolMain(int argc, char** argv) {
    stdoutLive();   // logs stream live to pipes/files

    // Every argument is checked BEFORE any work. `--help` used to fall through to
    // a cook of whatever project was found from the cwd, and an unknown option
    // was silently ignored — so a typo ran a cook (WO-063).
    bool cookAll = false, gc = false, gcPrune = false;
    std::string projectArg;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if      (a == "--help" || a == "-h") { std::fputs(kUsage, stdout); return 0; }
        else if (a == "--all")       cookAll = true;
        else if (a == "--gc")        gc      = true;
        else if (a == "--gc-prune")  { gc = true; gcPrune = true; }
        else if (!a.empty() && a[0] == '-') {
            std::fprintf(stderr, "engine_cook: unknown option '%s'\n%s", a.c_str(), kUsage);
            return 2;
        }
        else if (projectArg.empty()) projectArg = a;
        else {
            std::fprintf(stderr, "engine_cook: unexpected argument '%s'\n%s", a.c_str(), kUsage);
            return 2;
        }
    }

    // A project-dir that is not a directory is an error, not a cue to search
    // from the cwd: `engine_cook ~/typo` must not cook some other project.
    if (!projectArg.empty() && !std::filesystem::is_directory(projectArg)) {
        std::fprintf(stderr, "engine_cook: not a directory: %s\n%s", projectArg.c_str(), kUsage);
        return 2;
    }
    // project.json checked BEFORE load(): load() creates the project's folders,
    // which must not happen to a directory that is not a project.
    if (!projectArg.empty() && !std::filesystem::exists(std::filesystem::path(projectArg) / "project.json")) {
        std::fprintf(stderr, "engine_cook: no project found at %s (no project.json)\n%s",
                     projectArg.c_str(), kUsage);
        return 2;
    }
    ProjectContext project = projectArg.empty() ? ProjectContext::autoDetect()
                                                : ProjectContext::load(projectArg);

    if (project.projectRoot.empty() ||
        !std::filesystem::exists(project.projectRoot / "project.json")) {
        std::fprintf(stderr,
            "engine_cook: no project found%s%s\n%s",
            projectArg.empty() ? " (searched up from cwd)" : " at ",
            projectArg.empty() ? "" : projectArg.c_str(), kUsage);
        return 2;
    }

    LOG_INFO("Cook", "Project: %s  (%s)", project.projectRoot.string().c_str(),
             cookAll ? "whole registry [--all]" : "scene closure");

    const auto cacheRoot = project.projectRoot / ".cache";
    CookService cook(cacheRoot / "registry.db",
                     project.projectRoot,
                     project.assetsRoot,
                     cacheRoot);
    cook.setScope(cookAll ? CookService::Scope::WholeProject
                          : CookService::Scope::SceneClosure);
    // Scenes packed by the engine's component schemas (WO-092).
    cook.setScenePacker(EntitySerde::scenePacker());

    // GC is its own mode: collecting garbage and cooking in one invocation
    // would report against a cache the same run just changed.
    if (gc) {
        const auto st = cook.collectGarbage(gcPrune);
        return (gcPrune && st.orphanFiles != st.deleted) ? 1 : 0;
    }

    const auto run = cook.cookOnce();   // cumulative, not the last pass
    LOG_INFO("Cook", "Done — %d cooked, %d failed", run.cooked, run.failed);
    return run.failed > 0 ? 1 : 0;
}

int main(int argc, char** argv) {
    return cliGuardedMain("engine_cook", 1, [&] { return toolMain(argc, argv); });
}
