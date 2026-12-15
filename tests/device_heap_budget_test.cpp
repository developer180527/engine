// ── device_heap_budget_test — what bgfx holds for an empty game (WO-062) ────
//
// An empty project held 19.75 MB in bgfx: 16 MB of it the transient pools'
// default FLOOR (6 MB vertex + 2 MB index, for the submit and the render frame),
// which a game with nothing to draw never touches. The renderer now sets that
// floor for what a game draws (Renderer::kGameTransientVb/Ib) and runs one
// encoder (DR-0008). Measured 2026-12-02 on Metal: 4.36 MB, three runs alike.
//
// This opens an empty project in a real, HIDDEN window, draws frames, and fails
// if bgfx's peak heap passes the measured figure plus the margin below. Putting
// bgfx's defaults back (no maxEncoders, no transient floor) reads 19.75 MB and
// fails it; checked when this was written.
//
// Skips (exit 77) where there is no display, as eng_window_test does: the number
// is a real device's, and the headless renderer has no bgfx at all.
#include "render/device_heap.h"
#include "runtime/runtime.h"
#include "runtime/platform/platform.h"
#include "support/contract_runtime.h"

#include <cstdio>
#include <filesystem>
#include <fstream>

// The measured 4.36 MB, plus 1.5 MB for what moves between backends and
// machines (Metal's context and uniform cache are about 2 MB of it, and differ
// on other backends). An empty game's bgfx heap above this means a reservation
// came back; read the shutdown log's "bgfx heap" line and the init limits in
// src/render/renderer/device.cpp.
static constexpr double kBudgetMB = 4.36 + 1.5;

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("device_heap_budget_test: bgfx's heap for an empty game\n");

    auto platform = makeDefaultPlatform();
    if (!platform || !platform->windowControl() || platform->monitors().empty()) {
        std::printf("SKIP no display: the budget is a real device's\n");
        return 77;
    }

    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "engine_device_heap_budget_test";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "assets", ec);
    std::ofstream(root / "project.json") << R"({ "name": "device_heap_budget" })";

    EngineConfig cfg;
    cfg.projectRoot       = root;
    cfg.autoDetectProject = false;
    cfg.defaultScene      = false;
    cfg.openAssetDatabase = false;
    cfg.startHidden       = true;    // no window flashing on a developer's screen
    cfg.width = 640; cfg.height = 360;
    EngineRuntime rt;
    ContractRuntime contract;   // forward-bgfx draws behind the contract only (WO-099)
    if (!contract.init(rt, cfg, std::move(platform))) {
        std::printf("FAIL the engine did not start with a display present\n");
        return 1;
    }

    // Enough frames for both of bgfx's frame buffers to have been used, and a
    // few more so anything reserved lazily on a first frame is counted too.
    float dt = 1.0f / 60.0f;
    for (int i = 0; i < 30; ++i) {
        if (!rt.frameBegin(dt)) break;
        rt.tick(dt);
        rt.frameEnd();
    }
    const double peakMB = rdev::deviceHeapPeak() / 1048576.0;
    rt.shutdown();
    contract.release();
    fs::remove_all(root, ec);

    const bool ok = peakMB > 0.0 && peakMB <= kBudgetMB;
    std::printf("  %s  bgfx heap peak %.2f MB, budget %.2f MB\n", ok ? "ok   " : "FAIL ", peakMB, kBudgetMB);
    return ok ? 0 : 1;
}
