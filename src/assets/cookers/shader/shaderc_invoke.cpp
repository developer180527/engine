#include "assets/cookers/shader/shaderc_invoke.h"
#include <assetlib/shader_asset.h>

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>

#include "core/os/os_system.h"

namespace fs = std::filesystem;

namespace shadercook {

namespace {

int currentProcessId() { return (int)engine::os::processId(); }

// A scratch path unique per process AND per call. Two variants of the same
// shader compile concurrently under the task scheduler, so a name derived only
// from the source would have them overwrite each other's output — producing
// bytecode for the wrong feature mask, silently.
fs::path scratchPath(const char* tag) {
    static std::atomic<uint64_t> counter{ 0 };
    const uint64_t n = counter.fetch_add(1, std::memory_order_relaxed);
    char buf[128];
    std::snprintf(buf, sizeof(buf), "engine_shaderc_%d_%llu_%s",
                  currentProcessId(), (unsigned long long)n, tag);
    return fs::temp_directory_path() / buf;
}

std::string slurp(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return {};
    return std::string((std::istreambuf_iterator<char>(f)),
                       std::istreambuf_iterator<char>());
}

bool readBinary(const fs::path& p, std::vector<uint8_t>& out) {
    std::ifstream f(p, std::ios::binary | std::ios::ate);
    if (!f) return false;
    const std::streamsize n = f.tellg();
    if (n <= 0) return false;
    f.seekg(0);
    out.resize((size_t)n);
    return (bool)f.read((char*)out.data(), n);
}

} // namespace

fs::path findShaderc() {
    std::error_code ec;
    if (const char* env = std::getenv("ENGINE_SHADERC")) {
        const fs::path p(env);
        if (fs::exists(p, ec)) return p;
    }
#ifdef ENGINE_SHADERC_PATH
    {
        const fs::path p(ENGINE_SHADERC_PATH);
        if (fs::exists(p, ec)) return p;
    }
#endif
    return {};
}

std::vector<fs::path> defaultIncludeDirs() {
    std::vector<fs::path> out;
    std::error_code ec;
    auto add = [&](const std::string& s) {
        if (s.empty()) return;
        const fs::path p(s);
        if (fs::exists(p, ec)) out.push_back(p);
    };
    // ';' only, never ':' — a Windows path starts "C:\", so splitting on the
    // colon would shred every absolute path on that platform.
    auto split = [&](const char* list) {
        std::string cur;
        for (const char* c = list; ; ++c) {
            if (*c == ';' || *c == '\0') {
                add(cur); cur.clear();
                if (*c == '\0') break;
            } else {
                cur += *c;
            }
        }
    };
    if (const char* env = std::getenv("ENGINE_SHADER_INCLUDES")) split(env);
#ifdef ENGINE_SHADER_INCLUDE_LIST
    // Expands to a trailing-comma initializer list: "dir1","dir2",
    for (const char* d : { ENGINE_SHADER_INCLUDE_LIST }) add(d);
#endif
    return out;
}

CompileResult compileShader(const fs::path& shadercExe, const CompileRequest& req) {
    CompileResult res;

    std::error_code ec;
    if (shadercExe.empty() || !fs::exists(shadercExe, ec)) {
        res.error = "shaderc not found — set ENGINE_SHADERC or build bgfx::shaderc";
        return res;
    }
    if (!fs::exists(req.source, ec)) {
        res.error = "shader source not found: " + req.source.string();
        return res;
    }
    // Checked before spawning so the message names the host limitation rather
    // than surfacing as an opaque shaderc failure. A D3D profile on macOS is a
    // build-configuration mistake, not a broken shader.
    if (!assetlib::profileCookableOnThisHost(req.profile)) {
        res.error = std::string("profile '") + assetlib::profileName(req.profile)
                  + "' cannot be compiled on this host (needs a Windows"
                    " runner for D3D bytecode)";
        return res;
    }

    const fs::path outPath = scratchPath("out.bin");
    const fs::path logPath = scratchPath("log.txt");

    std::vector<std::string> args;   // after the program name
    args.push_back("-f");            args.push_back(req.source.string());
    args.push_back("-o");            args.push_back(outPath.string());
    args.push_back("--type");        args.push_back(
        req.stage == ShaderStage::Vertex ? "vertex" : "fragment");
    args.push_back("--platform");    args.push_back(
        assetlib::profileShadercPlatform(req.profile));
    args.push_back("--profile");     args.push_back(
        assetlib::profileShadercProfile(req.profile));
    if (!req.varyingDef.empty()) {
        args.push_back("--varyingdef"); args.push_back(req.varyingDef.string());
    }
    for (const auto& inc : req.includeDirs) {
        args.push_back("-i"); args.push_back(inc.string());
    }
    if (!req.defines.empty()) {
        // shaderc takes one semicolon-separated list, not repeated flags.
        std::string joined;
        for (size_t i = 0; i < req.defines.size(); ++i) {
            if (i) joined += ';';
            joined += req.defines[i];
        }
        args.push_back("--define"); args.push_back(joined);
    }
    args.push_back("-O"); args.push_back(std::to_string(req.optimize));

    // No shell, so shader paths with spaces stay one argument. stdout and
    // stderr both go to a FILE: a pipe would have to be drained while shaderc
    // runs, or it blocks once full, which happens only on the shaders with many
    // diagnostics, the ones whose output matters. A shader that fails must say
    // WHY: "cook failed" with no compiler message is useless to its author.
    const engine::os::ProcessResult run = engine::os::runProcess(shadercExe, args, logPath);
    if (!run.started) {
        res.error = "cannot spawn shaderc: " + run.error;
        fs::remove(logPath, ec);
        return res;
    }
    res.diagnostics = slurp(logPath);
    fs::remove(logPath, ec);
    if (!run.error.empty()) {
        res.error = "lost track of shaderc: " + run.error;
        fs::remove(outPath, ec);
        return res;
    }
    if (!run.exited) {
        res.error = "shaderc terminated abnormally";
        fs::remove(outPath, ec);
        return res;
    }
    if (run.exitCode != 0) {
        res.error = "shaderc failed (exit " + std::to_string(run.exitCode) + ")";
        fs::remove(outPath, ec);
        return res;
    }
    if (!readBinary(outPath, res.bytecode)) {
        // Exit 0 with no usable output is a failure, not an empty success: an
        // empty program would reach bgfx and fail there, far from the cause.
        res.error = "shaderc reported success but produced no output";
        fs::remove(outPath, ec);
        return res;
    }
    fs::remove(outPath, ec);
    res.ok = true;
    return res;
}

} // namespace shadercook
