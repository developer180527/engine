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
#include <cerrno>
#include <cstdlib>
#include <exception>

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

// A tool's main, with any exception that escaped it reported and turned into
// `code` instead of std::terminate (exit 134, nothing said but libc++'s line).
// std::filesystem throws on a name too long, a symlink loop, a path that is
// not a directory, or a name that is not UTF-8; the error_code overloads are
// right where a tool expects such a path, and this is the net under the rest.
template <class F>
int cliGuardedMain(const char* tool, int code, F&& body) {
    try {
        return body();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s: %s\n", tool, e.what());
    } catch (...) {
        std::fprintf(stderr, "%s: unexpected error\n", tool);
    }
    return code;
}

// A count: a whole number from 1 to `max`, all of `s` and nothing else.
// strtol alone took "1e3" as 1, "abc" as 0, and a 20-digit number as LONG_MAX,
// a run that never ends.
inline bool cliParseCount(const char* s, long max, long* out) {
    if (!s || *s < '0' || *s > '9') return false;
    errno = 0;
    char* end = nullptr;
    const long long v = std::strtoll(s, &end, 10);
    if (errno || *end || v < 1 || v > max) return false;
    *out = (long)v;
    return true;
}
constexpr long kCliMaxFrames = 100000000;   // --frames: about 19 days at 60 Hz
