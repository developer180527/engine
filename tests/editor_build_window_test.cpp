// ── editor_build_window_test — Build Game, through a stub tool (WO-131) ─────
//
// The editor builds a game by running engine_build as a child process and
// reading its result file. The window must stay responsive while it runs, show
// its output as it comes, and tell success, failure and a crash apart, never
// reading a crash as a success. Stop must end the tool and what it started.
// Here the test binary is its own stub tool: run with a project path and
// --addon-result=, it behaves as the project's folder name says.
//
//   success   output, then a result: ok, stages, a warning, the package
//   failure   a result: fail, with the error
//   crash     output, then killed before any result
//   garbage   a truncated result file, exit 0
//   hang      output, a grandchild, then waits until stopped
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include "core/os/os_system.h"
#include "editor/panels/build_window/model.h"

static int g_failures = 0;
#define CHECK(cond, ...) do {                                          \
    if (!(cond)) { std::printf("  FAIL  " __VA_ARGS__);                \
                   std::printf("\n"); ++g_failures; }                  \
    else { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); }   \
} while (0)

namespace fs = std::filesystem;
namespace addon = engine::addon;

// ── The stub tool ────────────────────────────────────────────────────────────
static int stub(const std::string& project, const std::string& result) {
    const std::string mode = fs::path(project).filename().string();
    std::printf("[engine_build] ══ preflight ══\n");
    std::fflush(stdout);
    if (mode == "success") {
        addon::Result r;
        r.verdict(addon::Verdict::Ok);
        for (const char* s : {"preflight ok", "cook ok", "compile ok", "pack ok: 2 pack(s)", "stage ok", "sign ok",
                              "package ok", "verify ok"})
            r.record("STAGE", s);
        r.record("WARNING", "mesh m.cooked references missing texture t.png");
        (void)r.recordExact("APP", (fs::path(project) / "dist" / "Game.app").string());
        (void)r.recordExact("PACKAGE", (fs::path(project) / "dist" / "Game-0.1.0-macos-arm64.dmg").string());
        std::string why;
        r.writeTo(result, why);
        std::printf("[engine_build] DONE\n");
        return 0;
    }
    if (mode == "failure") {
        addon::Result r;
        r.verdict(addon::Verdict::Fail);
        r.record("STAGE", "preflight ok");
        r.error("building engine_player failed");
        std::string why;
        r.writeTo(result, why);
        return 5;
    }
    if (mode == "garbage") {
        std::ofstream(result, std::ios::binary) << "ENGINE_ADDON_RESULT 1\nVERDICT ok\nSTAGE cook ok\n";   // no END
        return 0;
    }
    if (mode == "crash") {
        std::printf("[engine_build] ══ compile ══\n");
        std::fflush(stdout);
#if defined(_WIN32)
        *(volatile int*)nullptr = 0;
#else
        std::raise(SIGKILL);
#endif
    }
    if (mode == "hang") {
        // A grandchild that, if it outlives Stop, says so; then wait.
        const fs::path flag = fs::path(project) / "grandchild-survived";
        std::printf("[engine_build] compiling, forever\n");
        std::fflush(stdout);
        engine::os::runProcess(engine::os::executablePath(), {"--late", flag.string()}, fs::path(project) / "late.log");
        std::this_thread::sleep_for(std::chrono::hours(1));
    }
    return 99;
}

// ── The window's model, driven as the window drives it ───────────────────────
static fs::path g_tmp;

static buildwin::Outcome build(const char* mode, buildwin::Job& job, int timeoutMs, bool stopAfterOutput = false,
                               bool* sawOutputWhileRunning = nullptr) {
    const fs::path project = g_tmp / mode;
    fs::create_directories(project);
    buildwin::Request r;
    r.tool = engine::os::executablePath();
    r.project = project;
    r.platform = "macos";
    r.channel = "local";
    std::string why;
    if (!job.start(r, g_tmp / (std::string(mode) + "-scratch"), why)) {
        std::printf("        start: %s\n", why.c_str());
        return job.outcome();
    }
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (job.running() && std::chrono::steady_clock::now() < until) {
        job.poll();   // what the window does once a frame: never blocks
        if (job.running() && !job.lines().empty()) {
            if (sawOutputWhileRunning) *sawOutputWhileRunning = true;
            if (stopAfterOutput) {
                std::this_thread::sleep_for(std::chrono::milliseconds(300));   // the grandchild starts
                job.stop();
                stopAfterOutput = false;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return job.outcome();
}

static bool hasLine(const buildwin::Job& j, const char* text) {
    for (const auto& l : j.lines())
        if (l.find(text) != std::string::npos) return true;
    return false;
}

static void cases() {
    {
        std::printf("-- a build that succeeds --\n");
        buildwin::Job j;
        const auto o = build("success", j, 20000);
        CHECK(o.state == buildwin::State::Succeeded, "it reads as built (%s)", buildwin::stateName(o.state));
        CHECK(o.stages.size() == 8 && o.stages.back() == "verify ok", "every stage is listed (%zu)", o.stages.size());
        CHECK(o.warnings.size() == 1 && o.warnings[0].find("missing texture") != std::string::npos, "the warning is shown");
        CHECK(o.package.find("Game-0.1.0-macos-arm64.dmg") != std::string::npos && o.app.find("Game.app") != std::string::npos,
              "the package's path, for Reveal");
        CHECK(hasLine(j, "preflight") && hasLine(j, "DONE"), "the tool's output is in the window");
        CHECK(j.command().find("--addon-result=") != std::string::npos && j.command().find("--platform macos") != std::string::npos &&
                  j.command().find("--channel local") != std::string::npos,
              "it ran the tool with a result file, the platform and the channel");
    }
    {
        std::printf("-- a build that fails --\n");
        buildwin::Job j;
        const auto o = build("failure", j, 20000);
        CHECK(o.state == buildwin::State::Failed && o.error == "building engine_player failed",
              "it reads as failed, with the tool's error (%s)", o.error.c_str());
        CHECK(o.exitCode == 5, "exit 5: ran, and the verdict is fail");
    }
    {
        std::printf("-- a tool that crashes --\n");
        buildwin::Job j;
        const auto o = build("crash", j, 20000);
        CHECK(o.state == buildwin::State::Crashed && !o.error.empty(), "a crash with no result reads as a crash (%s)",
              o.error.c_str());
        CHECK(hasLine(j, "compile"), "its output up to the crash is kept");
    }
    {
        std::printf("-- a result file cut short --\n");
        buildwin::Job j;
        const auto o = build("garbage", j, 20000);
        CHECK(o.state == buildwin::State::Crashed && o.error.find("unreadable") != std::string::npos,
              "a truncated result with exit 0 is NOT a success (%s)", o.error.c_str());
    }
    {
        std::printf("-- Stop --\n");
        buildwin::Job j;
        bool live = false;
        const auto t0 = std::chrono::steady_clock::now();
        const auto o = build("hang", j, 15000, true, &live);
        const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        CHECK(live, "output reached the window while the tool was still running");
        CHECK(o.state == buildwin::State::Stopped && !j.running(), "Stop ends the build (%s, %lld ms)",
              buildwin::stateName(o.state), (long long)took);
        std::this_thread::sleep_for(std::chrono::milliseconds(2000));   // past the grandchild's 1.5 s
        CHECK(!fs::exists(g_tmp / "hang" / "grandchild-survived"), "...and what the tool started (the grandchild)");
    }
    {
        std::printf("-- a tool that is not there --\n");
        buildwin::Job j;
        buildwin::Request r;
        r.tool = g_tmp / "no-such-engine_build";
        r.project = g_tmp;
        std::string why;
        CHECK(!j.start(r, g_tmp / "missing-scratch", why) && j.outcome().state == buildwin::State::Failed && !j.running(),
              "Build reports it could not start, and nothing runs (%s)", why.c_str());
    }
    {
        std::printf("-- the targets the tool lists --\n");
        const auto t = buildwin::parseTargets(R"({"host":"macos","platforms":[
            {"id":"macos","buildable":true,"whyNot":"","defaultChannel":"local","minOs":"13.0",
             "channels":[{"name":"local","built":true},{"name":"mac-app-store","built":false}]},
            {"id":"linux","buildable":false,"whyNot":"needs a linux machine","defaultChannel":"local","minOs":"glibc-2.31",
             "channels":[{"name":"local","built":true}]}]})");
        CHECK(t.error.empty() && t.host == "macos" && t.platforms.size() == 2 && t.platforms[0].buildable &&
                  t.platforms[0].channels.size() == 2 && !t.platforms[0].channels[1].built &&
                  t.platforms[1].whyNot == "needs a linux machine",
              "platforms, whether each builds here, and their channels");
        CHECK(!buildwin::parseTargets("nonsense").error.empty(), "a list that does not parse says so");
    }
}

int main(int argc, char** argv) {
    if (argc >= 3 && std::strcmp(argv[1], "--late") == 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1500));
        std::ofstream(argv[2]) << "survived\n";
        return 0;
    }
    for (int i = 2; i < argc; ++i)
        if (std::strncmp(argv[i], "--addon-result=", 15) == 0) return stub(argv[1], argv[i] + 15);

    g_tmp = fs::temp_directory_path() / ("editor_build_window_test_" + std::to_string(engine::os::processId()));
    fs::remove_all(g_tmp);
    fs::create_directories(g_tmp);
    cases();
    std::error_code ec;
    fs::remove_all(g_tmp, ec);
    if (g_failures) {
        std::printf("\neditor_build_window_test: %d check(s) FAILED\n", g_failures);
        return 1;
    }
    std::printf("\neditor_build_window_test: all checks passed\n");
    return 0;
}
