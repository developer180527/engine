// engine_project — create and list engine projects from the command line.
//
//   engine_project create <dir> [--name <name>] [--template <id>]
//   engine_project list
//   engine_project templates
//
// SDK users without the editor scaffold projects with this; the editor's
// project hub calls the same engine_core code.
#include "cli_args.h"
#include "project/project_scaffold.h"
#include "project/known_projects.h"
#include "project/project_context.h"

#include <cstdio>
#include <cstring>
#include <string>

static const char* kUsage =
    "usage:\n"
    "  engine_project create <dir> [--name <name>] [--template <id>]\n"
    "  engine_project list\n"
    "  engine_project templates\n"
    "  engine_project --help\n"
    "\n"
    "exit: 0 done, 1 the command failed, 2 usage error (nothing was created)\n";

// Usage errors go to stderr with exit 2, and say WHAT was wrong; --help goes to
// stdout with exit 0. --help used to exit 2, and `create --help` created a
// project directory called "--help" (WO-063).
static int usageError(const char* what, const char* arg) {
    std::fprintf(stderr, "engine_project: %s '%s'\n%s", what, arg, kUsage);
    return 2;
}

static int toolMain(int argc, char** argv) {
    for (int i = 1; i < argc; ++i)
        if (!std::strcmp(argv[i], "--help") || !std::strcmp(argv[i], "-h")) {
            std::fputs(kUsage, stdout);
            return 0;
        }
    if (argc < 2) { std::fputs(kUsage, stderr); return 2; }
    const std::string cmd = argv[1];
    if ((cmd == "templates" || cmd == "list") && argc > 2)
        return usageError("unexpected argument", argv[2]);

    if (cmd == "templates") {
        for (const auto& t : project::templates())
            std::printf("%-10s %s — %s\n", t.id.c_str(), t.name.c_str(),
                        t.description.c_str());
        return 0;
    }

    if (cmd == "list") {
        auto list = project::KnownProjects::load();
        if (list.empty()) { std::printf("no known projects\n"); return 0; }
        for (const auto& kp : list)
            std::printf("%-24s %s%s\n", kp.name.c_str(),
                        kp.path.string().c_str(),
                        kp.exists() ? "" : "   (missing)");
        return 0;
    }

    if (cmd == "create") {
        if (argc < 3) { std::fputs(kUsage, stderr); return 2; }
        if (argv[2][0] == '-') return usageError("expected a directory, got option", argv[2]);
        if (!*argv[2]) return usageError("expected a directory, got", "\"\"");
        std::filesystem::path dir = argv[2];
        // "games/new/" names the directory "new": its filename() is empty.
        if (dir.filename().empty() && dir.has_parent_path()) dir = dir.parent_path();
        std::string name       = dir.filename().string();
        std::string templateId = "basic3d";
        for (int i = 3; i < argc; i += 2) {
            const bool known = !std::strcmp(argv[i], "--name") || !std::strcmp(argv[i], "--template");
            if (!known)        return usageError(argv[i][0] == '-' ? "unknown option" : "unexpected argument", argv[i]);
            if (i + 1 >= argc) return usageError("missing value for", argv[i]);
            (!std::strcmp(argv[i], "--name") ? name : templateId) = argv[i + 1];
        }

        std::string error;
        if (!project::create(dir, name, templateId, error)) {
            std::fprintf(stderr, "engine_project: %s\n", error.c_str());
            return 1;
        }
        project::KnownProjects::touch(name, std::filesystem::weakly_canonical(dir));
        std::printf("created '%s' (%s) at %s\n", name.c_str(),
                    templateId.c_str(), dir.string().c_str());
        return 0;
    }

    return usageError(cmd[0] == '-' ? "unknown option" : "unknown command", cmd.c_str());
}

int main(int argc, char** argv) {
    return cliGuardedMain("engine_project", 1, [&] { return toolMain(argc, argv); });
}
