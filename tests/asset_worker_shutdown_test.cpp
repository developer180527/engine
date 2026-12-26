// ── asset_worker_shutdown_test — the asset loads' thread stops before the mount ─
// AssetService loads on a thread of its own, and a load reads its file through
// the content mount (content::mount(): every assetlib read goes there). The
// runtime let the mount go in shutdown() and joined that thread only in its
// destructor, after: a load still running read the mount's root while it was
// cleared (TSan, script_torture on Linux, 2026-12-22). And the thread's stop
// flag was stored outside its lock, so a stop could miss the wake-up and the
// join wait for ever.
//
// Each round opens a project, asks for meshes that load or fail on that
// thread, and shuts down at once, with loads still queued and running. In the
// thread-sanitizer build a read after the clear is a report (and a failure);
// in every build a lost wake-up is a hang (ctest's timeout).
#include "runtime/platform/headless_platform.h"
#include "runtime/runtime.h"
#include "runtime/services/asset_service.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const fs::path root = fs::temp_directory_path() / "engine_asset_worker_shutdown_test";
    fs::remove_all(root);
    fs::create_directories(root / "assets");
    fs::create_directories(root / ".cache" / "meshs");
    std::ofstream(root / "project.json") << "{\"name\":\"stop\",\"assetRoot\":\"assets\"}";
    // Files the worker opens and reads (and refuses: not a mesh), so each
    // load spends its time reading through the mount.
    for (int i = 0; i < 8; ++i)
        std::ofstream(root / ".cache" / "meshs" / ("m" + std::to_string(i) + ".cooked"), std::ios::binary)
            << std::string(256 * 1024, 'x');

    constexpr int kRounds = 40;
    int opened = 0;
    for (int round = 0; round < kRounds; ++round) {
        EngineRuntime rt;
        EngineConfig cfg;
        cfg.projectRoot = root;
        cfg.defaultScene = false;
        cfg.openAssetDatabase = false;
        if (!rt.init(cfg, std::make_unique<HeadlessPlatform>()) || !rt.hasProject()) continue;
        ++opened;
        for (int i = 0; i < 8; ++i) {
            const std::string p = (root / ".cache" / "meshs" / ("m" + std::to_string(i) + ".cooked")).string();
            rt.assetService().loadMeshAsync(p.c_str());
        }
        rt.shutdown();   // loads queued and in flight: the worker stops before the mount goes
    }
    fs::remove_all(root);
    const bool ok = opened == kRounds;
    std::printf("%s: %d of %d rounds opened the project and shut down with loads in flight\n",
                ok ? "passed" : "FAILED", opened, kRounds);
    return ok ? 0 : 1;
}
