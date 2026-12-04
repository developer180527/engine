// assetlib_log_test — assetlib's messages reach the engine's log (WO-117).
//
// assetlib printed to stdout and stderr, so its messages (a scan, a cook that
// failed, a mesh file refused as corrupt) never reached the engine's log ring,
// which is what the console and a crash report read, and no level filter
// could quiet them. Now it logs through a hook, and engine::routeAssetLibLog
// points the hook at elog. Checked with real assetlib call sites, not the hook
// alone: a scan (Info) and a refused mesh file (Warning).
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>

#include <assetlib/asset_registry.h>
#include <assetlib/log.h>
#include <assetlib/mesh_asset.h>

#include "core/assetlib_log.h"
#include "core/logger.h"

namespace fs = std::filesystem;

static int g_failures = 0;
#define CHECK(c, ...) do { if(!(c)){std::printf("  FAIL  " __VA_ARGS__);std::printf("\n");++g_failures;} \
                           else {std::printf("  ok    " __VA_ARGS__);std::printf("\n");} } while(0)

// The newest ring entry since `from` under `tag` whose text contains `needle`.
static bool logged(uint64_t from, const char* tag, elog::Level level, const char* needle) {
    elog::Entry e;
    for (uint64_t s = from; s < elog::written(); ++s)
        if (elog::read(s, e) && std::strcmp(e.cat, tag) == 0 && e.level == level &&
            std::strstr(e.msg, needle))
            return true;
    return false;
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("assetlib_log_test\n");
    elog::setStdout(false);

    const fs::path root = fs::temp_directory_path() / "engine_assetlib_log_test";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "assets", ec);

    engine::routeAssetLibLog();

    // An Info line from a scan.
    uint64_t from = elog::written();
    assetlib::AssetRegistry reg;
    CHECK(reg.open(root / ".cache" / "registry.db"), "registry opens");
    reg.scan(root / "assets", root);
    CHECK(logged(from, "AssetLib", elog::Level::Info, "scan: 0 asset(s)"),
          "a scan's summary is in the engine's log, as AssetLib, at Info");

    // A Warning from a mesh file that is not one.
    { std::FILE* f = std::fopen((root / "bad.mesh").string().c_str(), "wb");
      if (f) { std::fputs("not a mesh at all, but long enough to have a header....", f); std::fclose(f); } }
    from = elog::written();
    assetlib::MeshAsset m;
    CHECK(!assetlib::loadMesh(m, root / "bad.mesh"), "a file that is not a mesh is refused");
    CHECK(logged(from, "MeshAsset", elog::Level::Warning, "bad.mesh"),
          "and the refusal is in the engine's log, as MeshAsset, at Warning");

    // The tag's level filter applies, as it does to any engine category.
    elog::Category* cat = elog::category("AssetLib");
    elog::setLevel(*cat, elog::Level::Info, false);
    from = elog::written();
    reg.scan(root / "assets", root);
    CHECK(!logged(from, "AssetLib", elog::Level::Info, "scan:"),
          "with AssetLib's Info turned off, the scan's line is filtered out");
    elog::setLevel(*cat, elog::Level::Info, true);

    // Unset, assetlib prints as it did; nothing reaches the ring.
    assetlib::setLogSink(nullptr);
    from = elog::written();
    reg.scan(root / "assets", root);
    CHECK(!logged(from, "AssetLib", elog::Level::Info, "scan:"),
          "with no hook set, assetlib prints instead (the default)");

    reg.close();
    fs::remove_all(root, ec);
    if (g_failures) { std::printf("\nassetlib_log_test: %d FAILURE(S)\n", g_failures); return 1; }
    std::printf("\nassetlib_log_test: all checks passed\n");
    return 0;
}
