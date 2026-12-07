// ── build_layout_test — where a package's parts go (WO-127, WO-129) ─────────
//
// A macOS app keeps code in Contents/MacOS and Contents/Frameworks and every
// other file in Contents/Resources, or its signature fails
// (macos.data-in-resources). Windows and Linux ship a folder. The layout comes
// from each profile's "layout" block; this test holds what engine_build makes
// of it: the paths, the kit module paths the shipped project.json names, the
// Info.plist, the package's file name, and the tree digest verify compares
// before and after running the game.
//
//   build_layout_test <src/tools/packaging/platforms>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>

#include <nlohmann/json.hpp>

#include "core/os/os_system.h"
#include "tools/packaging/build_layout.h"

static int g_failures = 0;
#define CHECK(cond, ...) do {                                          \
    if (!(cond)) { std::printf("  FAIL  " __VA_ARGS__);                \
                   std::printf("\n"); ++g_failures; }                  \
    else { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); }   \
} while (0)

namespace fs = std::filesystem;
using nlohmann::json;

static std::map<std::string, pkg::Profile> g_profiles;

static bool target(const std::string& platform, const json& build, pkg::Target& t, pkg::BuildSettings& s) {
    std::string why;
    return pkg::buildSettingsFromProject(json{{"name", "Last Rotor"}, {"build", build}}, s, why) &&
           pkg::resolveTarget(g_profiles.at(platform), s, t, why);
}

static void layouts() {
    std::printf("-- each platform's layout --\n");
    pkg::Target t;
    pkg::BuildSettings s;
    pkg::Layout L;
    std::string why;
    const fs::path out = "/out/macos";
    CHECK(target("macos", json{{"appId", "com.studio.lastrotor"}}, t, s) && pkg::layoutFor(t, s, out, L, why),
          "macOS lays out (%s)", why.c_str());
    CHECK(L.root == out / "LastRotor.app" && L.executable == out / "LastRotor.app/Contents/MacOS/LastRotor" &&
              L.libraries == out / "LastRotor.app/Contents/Frameworks" &&
              L.content == out / "LastRotor.app/Contents/Resources" &&
              L.metadata == out / "LastRotor.app/Contents/Info.plist",
          "macOS: an app bundle, code in MacOS and Frameworks, content in Resources");
    CHECK(pkg::kitModulePath(L, "libgame.dylib") == "../Frameworks/libgame.dylib",
          "a kit is named from the content folder: ../Frameworks/libgame.dylib");

    CHECK(target("linux", json::object(), t, s) && pkg::layoutFor(t, s, "/out/linux", L, why), "Linux lays out");
    CHECK(L.root == fs::path("/out/linux/LastRotor") && L.executable == fs::path("/out/linux/LastRotor/LastRotor") &&
              L.content == fs::path("/out/linux/LastRotor/content") && L.metadata.empty(),
          "Linux: a folder, the game at its top, content/ beside it");
    CHECK(pkg::kitModulePath(L, "libgame.so") == "../lib/libgame.so", "...kits in lib/ (../lib/libgame.so)");

    CHECK(target("windows", json::object(), t, s) && pkg::layoutFor(t, s, "/out/windows", L, why), "Windows lays out");
    CHECK(L.executable.filename() == "LastRotor.exe" && pkg::kitModulePath(L, "game.dll") == "../game.dll",
          "Windows: LastRotor.exe, kits beside it (../game.dll)");

    pkg::Profile broken = g_profiles.at("linux");
    broken.layout["content"] = "../../elsewhere";
    pkg::Target bt = t;
    bt.profile = &broken;
    CHECK(!pkg::layoutFor(bt, s, "/out/linux", L, why) && why.find("outside the package") != std::string::npos,
          "a layout that puts a part outside the package is refused (%s)", why.c_str());
    pkg::Profile xcode = g_profiles.at("linux");
    xcode.layoutStep = "xcode-project";
    bt.profile = &xcode;
    CHECK(!pkg::layoutFor(bt, s, "/out", L, why) && why.find("not built yet") != std::string::npos,
          "a layout step engine_build does not implement is refused by name (%s)", why.c_str());
}

static void plist() {
    std::printf("-- Info.plist --\n");
    pkg::Target t;
    pkg::BuildSettings s;
    target("macos",
           json{{"appId", "com.studio.lastrotor"}, {"version", "1.2.0"}, {"company", "Studio & Co"},
                {"platforms", {{"macos", {{"minOs", "14.0"}}}}}},
           t, s);
    const std::string p = pkg::infoPlist(t, s, "1.2.0", true);
    auto has = [&](const std::string& key, const std::string& value) {
        return p.find("<key>" + key + "</key>\n\t<string>" + value + "</string>") != std::string::npos;
    };
    CHECK(has("CFBundleIdentifier", "com.studio.lastrotor") && has("CFBundleExecutable", "LastRotor") &&
              has("CFBundleShortVersionString", "1.2.0") && has("CFBundleVersion", "1.2.0"),
          "identity, executable and version");
    CHECK(has("LSMinimumSystemVersion", "14.0"), "the project's min OS reaches LSMinimumSystemVersion");
    CHECK(has("CFBundlePackageType", "APPL") && has("LSApplicationCategoryType", "public.app-category.games") &&
              has("CFBundleIconFile", "AppIcon"),
          "an application, in Games, with its icon");
    CHECK(p.find("<key>CFBundleSupportedPlatforms</key>\n\t<array>\n\t\t<string>MacOSX</string>\n\t</array>") !=
              std::string::npos,
          "CFBundleSupportedPlatforms is an array, as in Apple's own bundles");
    CHECK(p.find("Studio &amp; Co") != std::string::npos && p.find("Studio & Co") == std::string::npos,
          "text is escaped for XML");
    CHECK(pkg::infoPlist(t, s, "1.2.0", false).find("CFBundleIconFile") == std::string::npos, "no icon, no icon key");
#if defined(__APPLE__)
    // Apple's own reader, when it is here.
    const fs::path f = fs::temp_directory_path() / ("build_layout_test_" + std::to_string(engine::os::processId()) + ".plist");
    std::ofstream(f) << p;
    const fs::path log = fs::path(f).concat(".log");
    const auto r = engine::os::runProcess("/usr/bin/plutil", {"-lint", f.string()}, log);
    CHECK(r.started && r.exited && r.exitCode == 0, "plutil -lint accepts it");
    std::error_code ec;
    fs::remove(f, ec);
    fs::remove(log, ec);
#endif
    CHECK(pkg::packageFileName(t, s, "dmg") == "LastRotor-1.2.0-macos-arm64.dmg", "the package is named %s",
          pkg::packageFileName(t, s, "dmg").c_str());
}

static void digests() {
    std::printf("-- the tree digest verify compares --\n");
    const fs::path d = fs::temp_directory_path() / ("build_layout_tree_" + std::to_string(engine::os::processId()));
    fs::remove_all(d);
    fs::create_directories(d / "Contents" / "Resources");
    std::ofstream(d / "Contents" / "Resources" / "a.epak") << "packs";
    std::ofstream(d / "Contents" / "Info.plist") << "plist";
    const auto before = pkg::treeDigest(d);
    CHECK(before.size() == 2 && pkg::treeDifference(before, pkg::treeDigest(d)).empty(), "an untouched tree digests the same");
    std::ofstream(d / "Contents" / "Resources" / "save.dat") << "a save game";
    std::string diff = pkg::treeDifference(before, pkg::treeDigest(d));
    CHECK(diff.find("save.dat") != std::string::npos, "a file the game wrote is named (%s)", diff.c_str());
    fs::remove(d / "Contents" / "Resources" / "save.dat");
    std::ofstream(d / "Contents" / "Info.plist") << "PLIST";
    diff = pkg::treeDifference(before, pkg::treeDigest(d));
    CHECK(diff.find("Info.plist") != std::string::npos, "a file changed in place, same size, is named (%s)", diff.c_str());
    pkg::Digest a, b;
    a.add("ab").add("c");
    b.add("a").add("bc");
    CHECK(a.hex() != b.hex() && a.hex().size() == 16, "a digest tells \"ab\"+\"c\" from \"a\"+\"bc\"");
    std::error_code ec;
    fs::remove_all(d, ec);
}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::printf("usage: build_layout_test <platforms-dir>\n");
        return 2;
    }
    std::string why;
    if (!pkg::loadProfiles(argv[1], g_profiles, why)) {
        std::printf("FAIL: the profiles do not load: %s\n", why.c_str());
        return 1;
    }
    layouts();
    plist();
    digests();
    if (g_failures) {
        std::printf("\nbuild_layout_test: %d check(s) FAILED\n", g_failures);
        return 1;
    }
    std::printf("\nbuild_layout_test: all checks passed\n");
    return 0;
}
