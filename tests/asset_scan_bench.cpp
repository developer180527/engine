// asset_scan_bench — what AssetRegistry::scan costs, cold and warm (WO-144).
//
// A project of N small assets in a temporary folder: a cold scan (an empty
// cache: every file hashed, every sidecar written), then warm scans of the
// same tree with nothing changed, which is an editor's or a cook's start. The
// median of the warm scans is the number that matters. Measured 2026-12-19,
// 5 000 assets, Release on an M-series Mac: 79 ms warm before sidecars, 113 ms
// with them (WO-144's log has the steps between).
//
//   asset_scan_bench [N=5000] [warm runs=9]
#include <assetlib/asset_registry.h>
#include <assetlib/log.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using clk = std::chrono::steady_clock;

static void quiet(assetlib::LogLevel, const char*, const char*) {}

static double msSince(clk::time_point t) { return std::chrono::duration<double, std::milli>(clk::now() - t).count(); }

int main(int argc, char** argv) {
    const int n = argc > 1 ? std::atoi(argv[1]) : 5000;
    const int runs = argc > 2 ? std::atoi(argv[2]) : 9;
    assetlib::setLogSink(&quiet);
    const fs::path proj = fs::temp_directory_path() / "engine_asset_scan_bench";
    const fs::path assets = proj / "assets";
    fs::remove_all(proj);
    const char* exts[] = {".png", ".glb", ".material", ".prefab", ".wav"};
    for (int i = 0; i < n; ++i) {
        const fs::path p = assets / ("d" + std::to_string(i % 50)) / ("a" + std::to_string(i) + exts[i % 5]);
        fs::create_directories(p.parent_path());
        std::ofstream(p, std::ios::binary) << "asset " << i << std::string(200, 'x');
    }
    assetlib::AssetRegistry reg;
    if (!reg.open(proj / ".cache" / "registry.db")) { std::printf("registry did not open\n"); return 1; }
    clk::time_point t = clk::now();
    reg.scan(assets, proj);
    const double cold = msSince(t);
    size_t sidecars = 0;
    for (const auto& e : fs::recursive_directory_iterator(assets)) sidecars += e.path().extension() == ".asset";

    auto warm = [&] {
        std::vector<double> ms;
        for (int r = 0; r < runs; ++r) { t = clk::now(); reg.scan(assets, proj); ms.push_back(msSince(t)); }
        std::sort(ms.begin(), ms.end());
        return ms;
    };
    const std::vector<double> with = warm();
    std::printf("assets %d  sidecars %zu\n", n, sidecars);
    std::printf("cold scan          %8.1f ms  (%.2f us/asset)\n", cold, cold * 1000 / n);
    std::printf("warm, sidecars     %8.1f ms  median  (%.2f us/asset; best %.1f, worst %.1f)\n",
                with[with.size() / 2], with[with.size() / 2] * 1000 / n, with.front(), with.back());
    fs::remove_all(proj);
    return 0;
}
