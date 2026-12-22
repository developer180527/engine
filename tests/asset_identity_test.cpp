// asset_identity_test — an asset's identity in its committed sidecar (WO-144, DR-0049).
//
// A project's assets, scanned by assetlib::AssetRegistry::scan:
//   1. every asset gets `<file>.asset` holding the uuid its record has;
//   2. a clone with no .cache: a fresh registry gives every asset the same
//      uuid, from the sidecars (no path, no content hash);
//   3. a file moved outside the editor with its sidecar, and changed on the
//      way, keeps its uuid (content-hash move detection could not);
//   4. a copied pair (two files, one sidecar uuid): the original keeps it,
//      the copy gets its own, written into its sidecar, and is told so;
//   5. a cache from before sidecars: its uuids are written down as they are;
//   6. a sidecar that says otherwise than this machine's cache wins;
//   7. an orphaned sidecar and a malformed one are reported, never touched;
//   8. a scan with nothing changed rewrites no sidecar;
//   9. the editor's Assets panel hides sidecars, and its Rename and Delete
//      take an asset's sidecar along; Duplicate does not (a new asset).
#include <assetlib/asset_registry.h>
#include <assetlib/log.h>

#include "editor/panels/asset_browser/actions.h"
#include "editor/panels/asset_browser/scan.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

static int g_failures = 0;
#define CHECK(cond, ...) do { if (cond) { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); } \
    else { std::printf("  FAIL  " __VA_ARGS__); std::printf("  (line %d)\n", __LINE__); ++g_failures; } } while (0)

static std::vector<std::string> g_log;
static void sink(assetlib::LogLevel, const char*, const char* m) { g_log.push_back(m); }
static int logged(const std::string& needle) {
    int n = 0;
    for (const std::string& l : g_log) n += l.find(needle) != std::string::npos;
    return n;
}

static void writeFile(const fs::path& p, const std::string& text) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << text;
}
static std::string readFile(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}
// The uuid a sidecar names, or "".
static std::string sidecarUuid(const fs::path& asset) {
    const std::string t = readFile(fs::path(asset.string() + assetlib::kSidecarSuffix));
    const size_t a = t.find("uuid = \"");
    if (a == std::string::npos) return {};
    return t.substr(a + 8, 36);
}
static std::string uuidOf(assetlib::AssetRegistry& reg, const std::string& rel) {
    auto r = reg.findBySourcePath(rel);
    return r ? r->uuid.toString() : std::string();
}

int main() {
    assetlib::setLogSink(&sink);
    const fs::path proj = fs::temp_directory_path() / "engine_asset_identity_test";
    const fs::path assets = proj / "assets";
    fs::remove_all(proj);
    writeFile(assets / "crate.png", "crate pixels");
    writeFile(assets / "models" / "barrel.glb", "barrel bytes");
    writeFile(assets / "door.prefab", "{}");

    std::string crate, barrel, door;
    {
        assetlib::AssetRegistry reg;
        CHECK(reg.open(proj / ".cache" / "registry.db"), "registry opens");
        reg.scan(assets, proj);
        crate = uuidOf(reg, "assets/crate.png");
        barrel = uuidOf(reg, "assets/models/barrel.glb");
        door = uuidOf(reg, "assets/door.prefab");
        CHECK(!crate.empty() && !barrel.empty() && !door.empty(), "three assets registered");
        CHECK(sidecarUuid(assets / "crate.png") == crate && sidecarUuid(assets / "models" / "barrel.glb") == barrel &&
                  sidecarUuid(assets / "door.prefab") == door,
              "1. each has a sidecar holding its record's uuid");
        CHECK(readFile(assets / "crate.png.asset").rfind("# ", 0) == 0, "   which says what it is, in a comment");
        CHECK(!reg.findBySourcePath("assets/crate.png.asset"), "   and is not an asset itself");

        const auto stamp = fs::last_write_time(assets / "crate.png.asset");
        reg.scan(assets, proj);
        CHECK(fs::last_write_time(assets / "crate.png.asset") == stamp, "8. a scan with nothing changed rewrites no sidecar");
    }

    // 2. A clone: the cache is gone, and the files moved to names a path-
    // derived uuid would not give (so only the sidecars can say).
    fs::remove_all(proj / ".cache");
    fs::rename(assets / "crate.png", assets / "crate_old_name_check.png");
    fs::rename(assets / "crate.png.asset", assets / "crate_old_name_check.png.asset");
    {
        assetlib::AssetRegistry reg;
        CHECK(reg.open(proj / ".cache" / "registry.db"), "a fresh registry, as a clone has");
        reg.scan(assets, proj);
        CHECK(uuidOf(reg, "assets/crate_old_name_check.png") == crate && uuidOf(reg, "assets/models/barrel.glb") == barrel &&
                  uuidOf(reg, "assets/door.prefab") == door,
              "2. every asset has its committed uuid again, with no cache and under a new name");
    }
    fs::rename(assets / "crate_old_name_check.png", assets / "crate.png");
    fs::rename(assets / "crate_old_name_check.png.asset", assets / "crate.png.asset");

    assetlib::AssetRegistry reg;
    CHECK(reg.open(proj / ".cache" / "registry.db"), "the registry, kept from here");
    reg.scan(assets, proj);
    CHECK(uuidOf(reg, "assets/crate.png") == crate, "   crate is back at its own path, as itself");

    // 3. Moved outside the editor, with its sidecar, and edited on the way.
    fs::create_directories(assets / "props");
    fs::rename(assets / "models" / "barrel.glb", assets / "props" / "barrel2.glb");
    fs::rename(assets / "models" / "barrel.glb.asset", assets / "props" / "barrel2.glb.asset");
    writeFile(assets / "props" / "barrel2.glb", "barrel bytes, edited");
    g_log.clear();
    reg.scan(assets, proj);
    CHECK(uuidOf(reg, "assets/props/barrel2.glb") == barrel && !reg.findBySourcePath("assets/models/barrel.glb"),
          "3. moved and edited: the same uuid at the new path (%s)", uuidOf(reg, "assets/props/barrel2.glb").c_str());
    {
        auto r = reg.findBySourcePath("assets/props/barrel2.glb");
        CHECK(r && r->state == assetlib::AssetState::Stale, "   and stale, because its content changed");
    }

    // 4. A copied pair.
    fs::copy_file(assets / "door.prefab", assets / "door_copy.prefab");
    fs::copy_file(assets / "door.prefab.asset", assets / "door_copy.prefab.asset");
    g_log.clear();
    reg.scan(assets, proj);
    const std::string copy = uuidOf(reg, "assets/door_copy.prefab");
    CHECK(uuidOf(reg, "assets/door.prefab") == door && !copy.empty() && copy != door,
          "4. a copied pair: the original keeps its uuid, the copy gets its own");
    CHECK(sidecarUuid(assets / "door_copy.prefab") == copy, "   written into the copy's sidecar");
    CHECK(logged("Copied: assets/door_copy.prefab") == 1, "   and said once");

    // 5. A cache from before sidecars: no sidecars, records already there.
    fs::remove(assets / "crate.png.asset");
    reg.scan(assets, proj);
    CHECK(sidecarUuid(assets / "crate.png") == crate, "5. an asset the cache knew, with no sidecar: its uuid written down as it was");

    // 6. The sidecar says otherwise (a teammate's identity pulled over a path
    // this cache named itself): the sidecar wins.
    const std::string theirs = "6b1f0c2e-9a4d-4c3b-8e7f-0123456789ab";
    writeFile(assets / "crate.png.asset", "uuid = \"" + theirs + "\"\n");
    g_log.clear();
    reg.scan(assets, proj);
    CHECK(uuidOf(reg, "assets/crate.png") == theirs && !reg.findByUUID(assetlib::UUID::fromString(crate)),
          "6. a committed uuid differing from the cache's wins, and the old row goes");
    CHECK(sidecarUuid(assets / "crate.png") == theirs, "   the sidecar left as committed");

    // 7. An orphaned sidecar and a malformed one.
    writeFile(assets / "gone.png.asset", "uuid = \"" + barrel + "\"\n");
    writeFile(assets / "door.prefab.asset", "not a sidecar\n");
    g_log.clear();
    reg.scan(assets, proj);
    CHECK(fs::exists(assets / "gone.png.asset") && logged("gone.png.asset has no asset beside it") == 1,
          "7. an orphaned sidecar is reported and left");
    CHECK(readFile(assets / "door.prefab.asset") == "not a sidecar\n" && logged("door.prefab.asset is not an asset sidecar") == 1 &&
              uuidOf(reg, "assets/door.prefab") == door,
          "   a malformed one is reported, left as it is, and the asset keeps its uuid");

    // 9. The editor's Assets panel.
    {
        const std::vector<ab::FileEntry> listed = ab::scanDir(assets, nullptr, nullptr, proj, proj / ".cache");
        bool sidecarListed = false, crateListed = false;
        for (const ab::FileEntry& e : listed) {
            sidecarListed |= e.name.size() > 6 && e.name.compare(e.name.size() - 6, 6, ".asset") == 0;
            crateListed |= e.name == "crate.png";
        }
        CHECK(crateListed && !sidecarListed, "9. the Assets panel lists the asset and not its sidecar");
        CHECK(ab::renamePath(assets / "crate.png", "box.png") && fs::exists(assets / "box.png.asset") &&
                  !fs::exists(assets / "crate.png.asset"),
              "   Rename takes the sidecar along");
        reg.scan(assets, proj);
        CHECK(uuidOf(reg, "assets/box.png") == theirs, "   and the renamed asset is itself");
        const std::string dup = ab::duplicatePath(assets / "box.png");
        CHECK(!dup.empty() && !fs::exists(dup + ".asset"), "   Duplicate copies the asset, not its identity");
        reg.scan(assets, proj);
        const std::string dupUuid = uuidOf(reg, fs::path(dup).lexically_relative(proj).generic_string());
        CHECK(!dupUuid.empty() && dupUuid != theirs && sidecarUuid(dup) == dupUuid, "   the scan names the duplicate anew");
        CHECK(ab::deletePath(assets / "box.png") && !fs::exists(assets / "box.png.asset"), "   Delete removes the sidecar with its asset");
    }

    assetlib::setLogSink(nullptr);
    reg.close();   // Windows deletes no open file
    fs::remove_all(proj);
    std::printf(g_failures ? "\nFAILED: %d\n" : "\nall passed\n", g_failures);
    return g_failures ? 1 : 0;
}
