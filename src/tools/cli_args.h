#pragma once
// ── cli_args.h — the argument contract every engine CLI tool keeps (WO-063) ──
//
//   --help / -h      usage to stdout, exit 0, nothing else done
//   unknown option   "unknown option" + usage to stderr, exit 2, nothing done
//
// The tools with options of their own (engine_cook, engine_build, engine_host,
// engine_player, engine_project, engine_module_probe) check them in their own
// parsers. This is for the tools whose arguments are ONLY positional, where
// anything starting with '-' is a mistake — before this, scene_resave and
// profiler_frames took `--bogus` as a project directory and ran.
// tests/cli_contract_test.cmake runs every tool against both rules.
#include <cstdio>
#include <cstring>

// Returns -1 to carry on, or the exit code to return now.
inline int cliCheckPositionalOnly(int argc, char** argv, const char* tool,
                                  const char* usage, int maxPositional) {
    for (int i = 1; i < argc; ++i)
        if (!std::strcmp(argv[i], "--help") || !std::strcmp(argv[i], "-h")) {
            std::fputs(usage, stdout);
            return 0;
        }
    int positional = 0;
    for (int i = 1; i < argc; ++i) {
        if (argv[i][0] == '-') {
            std::fprintf(stderr, "%s: unknown option '%s'\n%s", tool, argv[i], usage);
            return 2;
        }
        if (++positional > maxPositional) {
            std::fprintf(stderr, "%s: unexpected argument '%s'\n%s", tool, argv[i], usage);
            return 2;
        }
    }
    return -1;
}
