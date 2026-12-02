// ── boot_once_test — opening a project does its work ONCE (WO-063) ─────────
//
// The editor's boot log showed the project's input contexts loaded twice:
// EngineRuntime::init() handed the project root to InputManager::init(), which
// loaded input.json, and then init() called openProject(), which loaded it
// again. Harmless today (the second load replaces the first) but it is boot work
// done twice, and it is the shape the other doubled boot work had too.
//
// Counted from the log rather than from a hook in the input manager, because the
// log line is what the owner saw and what a regression would bring back.
#include "core/logger.h"
#include "runtime/platform/headless_platform.h"
#include "runtime/runtime.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>

static int g_failures = 0;
#define CHECK(cond, ...)                                                    \
    do {                                                                    \
        if (cond) { std::printf("  ok    "); std::printf(__VA_ARGS__); std::printf("\n"); } \
        else { ++g_failures; std::printf("  FAIL  "); std::printf(__VA_ARGS__);           \
               std::printf("  (%s:%d)\n", __FILE__, __LINE__); }           \
    } while (0)

static int countSince(uint64_t from, const char* needle) {
    int n = 0;
    elog::Entry e{};
    for (uint64_t q = from; q < elog::written(); ++q)
        if (elog::read(q, e) && std::strstr(e.msg, needle)) ++n;
    return n;
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("boot_once_test\n");
    namespace fs = std::filesystem;

    const fs::path root = fs::temp_directory_path() / "engine_boot_once_test";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "assets", ec);
    std::ofstream(root / "project.json") << R"({ "name": "boot_once" })";
    std::ofstream(root / "input.json") << R"({ "contexts": [
        { "name": "gameplay", "actions": [
            { "name": "jump", "type": "digital", "bindings": ["key:Space"] } ] } ] })";

    // Info lines are what is being counted; game-facing defaults may quiet them.
    elog::pinVerbose(true);
    const uint64_t at = elog::written();
    EngineRuntime rt;
    EngineConfig cfg;
    cfg.projectRoot       = root;
    cfg.defaultScene      = false;
    cfg.openAssetDatabase = false;
    const bool booted = rt.init(cfg, std::make_unique<HeadlessPlatform>());
    CHECK(booted && rt.hasProject(), "an engine on a one-context project");
    std::printf("\n-- the project's input contexts load once --\n");
    const int loads = countSince(at, "context(s) loaded");
    CHECK(loads == 1, "input.json loaded once per project open (%d)", loads);

    rt.shutdown();
    fs::remove_all(root, ec);
    std::printf(g_failures ? "\nFAILED: %d\n" : "\nall passed\n", g_failures);
    return g_failures ? 1 : 0;
}
