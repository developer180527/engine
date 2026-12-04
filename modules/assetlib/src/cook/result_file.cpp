// ── The worker's sidecar result protocol, parse side ──────────────────────────
// A cook worker reports its outcome through a file, not stdout (cookers print
// freely). Framing and validation live in assetlib/cook_result_file.h, shared
// with the writer; this is the part that turns a validated body into a
// CookResult. Also the per-task memory cap, which both spawn paths need.
#include "cook/dispatch.h"
#include "cook/dispatch_internal.h"
#include "cook/env.h"
#include "assetlib/cook_result_file.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <thread>

#if defined(_WIN32)
// Guarded: the top-level CMakeLists already defines both for MSVC
// (add_compile_definitions), and an unguarded #define here is
// "warning C4005: macro redefinition" on every Windows TU that includes
// this. Harmless individually, and collectively it buries the warnings
// that mean something.
    #ifndef WIN32_LEAN_AND_MEAN
    #  define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
    #  define NOMINMAX
    #endif
    #include <windows.h>
#else
    #include <sys/resource.h>
    #include <sys/wait.h>
    #include <signal.h>
    #include <unistd.h>
#endif

namespace assetlib {

CookResult finishFromResultFile(const std::filesystem::path& resultPath,
                                const CookContext& ctx,
                                const std::string& exitDesc) {
    namespace fs = std::filesystem;
    auto cleanup = [&] { std::error_code e; fs::remove(resultPath, e); };

    std::ifstream f(resultPath, std::ios::binary);
    if (!f)
        return { .success=false,
                 .error="cook worker " + exitDesc + " without writing a result" };

    const std::string raw((std::istreambuf_iterator<char>(f)),
                           std::istreambuf_iterator<char>());
    f.close();

    // Validate the frame BEFORE reading a single field. `RESULT ok` is the first
    // body line, so a worker killed mid-write leaves a file that parses as a
    // clean success with its OUTPUT lines missing — and the asset commits
    // without its siblings. Refuse anything whose trailer does not agree with
    // its body; an incomplete result is a failed cook, not a successful one.
    cookresult::Parsed parsed;
    std::string why;
    const bool usable = cookresult::parse(raw, parsed, why);
    cleanup();
    if (!usable)
        return { .success=false,
                 .error="cook worker " + exitDesc + ", but its result file is "
                        "unusable: " + why };
    for (const auto& o : parsed.outputs)
        if (ctx.addOutput) ctx.addOutput(fs::path(o));
    for (const auto& d : parsed.deps)
        if (ctx.addDependency) ctx.addDependency(UUID::fromString(d));

    if (parsed.verdict == "ok")   return { .success=true };
    if (parsed.verdict == "skip") return { .success=false, .skipped=true, .error=parsed.error };
    return { .success=false, .error=parsed.error };
}

// The per-task memory cap in MB: 2x the cooker's estimate with a 1 GB floor
// (estimates are ceilings, not promises), or COOK_TASK_MEM_CAP_MB verbatim.
long taskMemCapMb(ICooker& cooker, const CookContext& ctx) {
    long capMb = envLong("COOK_TASK_MEM_CAP_MB", 0);
    if (capMb <= 0)
        capMb = std::max((long)((cooker.estimatePeakBytes(ctx) * 2) >> 20), 1024L);
    return capMb;
}

} // namespace assetlib
