#include "assets/cookers/shader/slangc_invoke.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <mutex>

#include "core/os/os_system.h"

namespace fs = std::filesystem;

namespace shadercook {

namespace {

// Unique per process and per call: variants compile concurrently.
fs::path scratchPath(const char* tag) {
    static std::atomic<uint64_t> counter{0};
    const uint64_t n = counter.fetch_add(1, std::memory_order_relaxed);
    char buf[128];
    std::snprintf(buf, sizeof(buf), "engine_slangc_%d_%llu_%s",
                  (int)engine::os::processId(), (unsigned long long)n, tag);
    return fs::temp_directory_path() / buf;
}

std::string slurp(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return {};
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

std::string trim(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\n')) ++i;
    return s.substr(i);
}

} // namespace

fs::path findSlangc() {
    std::error_code ec;
    if (const char* env = std::getenv("ENGINE_SLANGC")) {
        const fs::path p(env);
        if (fs::exists(p, ec)) return p;
    }
#ifdef ENGINE_SLANGC_PATH
    {
        const fs::path p(ENGINE_SLANGC_PATH);
        if (fs::exists(p, ec)) return p;
    }
#endif
    return {};
}

std::string slangcVersion(const fs::path& exe) {
    static std::mutex mu;
    static std::map<fs::path, std::string> known;
    std::lock_guard<std::mutex> lock(mu);
    if (const auto it = known.find(exe); it != known.end()) return it->second;
    std::string v;
    std::error_code ec;
    if (!exe.empty() && fs::exists(exe, ec)) {
        const fs::path log = scratchPath("version.txt");
        const auto run = engine::os::runProcess(exe, {"-v"}, log);
        if (run.started && run.exited && run.exitCode == 0) v = trim(slurp(log));
        fs::remove(log, ec);
    }
    return known[exe] = v;
}

std::string metalCompilerVersion() {
    static std::mutex mu;
    static bool asked = false;
    static std::string v;
    std::lock_guard<std::mutex> lock(mu);
    if (asked) return v;
    asked = true;
#if defined(__APPLE__)
    const fs::path log = scratchPath("metal-version.txt");
    const auto run = engine::os::runProcess("/usr/bin/xcrun", {"metal", "--version"}, log);
    if (run.started && run.exited && run.exitCode == 0) {
        // The first line only: the rest names where the toolchain is mounted,
        // which moves with no change to the compiler.
        const std::string out = slurp(log);
        v = trim(out.substr(0, out.find('\n')));
    }
    std::error_code ec;
    fs::remove(log, ec);
#endif
    return v;
}

CompileResult compileSlang(const fs::path& exe, const SlangRequest& req, SlangTarget target) {
    CompileResult res;
    std::error_code ec;
    if (exe.empty() || !fs::exists(exe, ec)) {
        res.error = "slangc not found — set ENGINE_SLANGC, or configure with "
                    "-DENGINE_SLANGC=<the pinned slangc> (cmake/EngineSlang.cmake)";
        return res;
    }
    if (!fs::exists(req.source, ec)) {
        res.error = "shader source not found: " + req.source.string();
        return res;
    }

    const bool wgsl = target == SlangTarget::Wgsl;
    const bool reflect = wgsl || target == SlangTarget::Metallib;
    const fs::path outPath = scratchPath(wgsl ? "out.wgsl"
                                         : target == SlangTarget::Dxbc ? "out.dxbc"
                                         : target == SlangTarget::Metallib ? "out.metallib"
                                         : "out.spv");
    const fs::path logPath = scratchPath("log.txt");
    const fs::path reflPath = scratchPath("reflection.json");
    std::vector<std::string> args{
        req.source.string(),
        "-entry", req.entry,
        "-stage", req.stage == ShaderStage::Vertex ? "vertex" : "fragment",
        // A warning is a shader that is not what its author thinks it is.
        "-warnings-as-errors", "all",
        "-o", outPath.string()};
    switch (target) {
    case SlangTarget::Wgsl:
        for (const char* a : {"-target", "wgsl", "-reflection-json"}) args.push_back(a);
        args.push_back(reflPath.string());
        break;
    case SlangTarget::BgfxSpirv:
        for (const char* a : {"-target", "spirv", "-profile", "glsl_450", "-capability", "spirv_1_3",
                              "-emit-spirv-via-glsl", "-fvk-use-dx-layout",
                              "-matrix-layout-column-major"})
            args.push_back(a);
        break;
    case SlangTarget::Metallib:
        // 39029: librhi's bindless heaps name D3D registers, which the
        // metallib target reports; librhi's manual says to expect it.
        for (const char* a : {"-target", "metallib", "-warnings-disable", "39029", "-reflection-json"})
            args.push_back(a);
        args.push_back(reflPath.string());
        break;
    case SlangTarget::Dxbc:
        for (const char* a : {"-target", "dxbc", "-profile", "sm_5_0", "-matrix-layout-column-major"})
            args.push_back(a);
        break;
    }
    for (const auto& inc : req.includeDirs) { args.push_back("-I"); args.push_back(inc.string()); }
    for (const auto& d : req.defines) args.push_back("-D" + d);

    const engine::os::ProcessResult run = engine::os::runProcess(exe, args, logPath);
    if (!run.started) {
        res.error = "cannot spawn slangc: " + run.error;
        fs::remove(logPath, ec);
        return res;
    }
    res.diagnostics = slurp(logPath);
    fs::remove(logPath, ec);
    if (!run.error.empty() || !run.exited) {
        res.error = run.error.empty() ? "slangc terminated abnormally"
                                      : "lost track of slangc: " + run.error;
    } else if (run.exitCode != 0) {
        res.error = "slangc failed (exit " + std::to_string(run.exitCode) + ")";
    } else {
        const std::string code = slurp(outPath);
        if (code.empty())
            res.error = "slangc reported success but produced no output";
        else {
            res.bytecode.assign(code.begin(), code.end());
            if (reflect) res.reflection = slurp(reflPath);
            if (reflect && res.reflection.empty())
                res.error = "slangc reported success but wrote no reflection";
            else
                res.ok = true;
        }
    }
    fs::remove(outPath, ec);
    fs::remove(reflPath, ec);
    return res;
}

} // namespace shadercook
