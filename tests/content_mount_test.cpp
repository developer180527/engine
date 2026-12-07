// ── content_mount_test — one place every runtime read goes through (WO-128) ──
//
// In development the content is loose files under the project; in a shipped
// game it is packs under <root>/packs/. The runtime asks the mount by path and
// never knows which: so the mount must give the same bytes for the same path
// either way, list a folder as the union of both, refuse two packs claiming one
// path (which one wins would depend on directory order), and leave paths
// outside the root alone. Also here: the user folder a game writes to, which is
// never inside the package.
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "core/content/content_mount.h"
#include "core/content/user_folder.h"
#include "core/os/os_system.h"
#include "tools/packaging/pack_writer.h"

static int g_failures = 0;
#define CHECK(cond, ...) do {                                          \
    if (!(cond)) { std::printf("  FAIL  " __VA_ARGS__);                \
                   std::printf("\n"); ++g_failures; }                  \
    else { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); }   \
} while (0)

namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;

static void writeFile(const fs::path& p, const std::string& s) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << s;
}

static bool pack(const fs::path& out, const std::vector<std::pair<std::string, std::string>>& files, const fs::path& src) {
    std::vector<pkg::PackInput> in;
    for (const auto& [k, body] : files) {
        writeFile(src / k, body);
        in.push_back({k, src / k, pkg::isStreamedKey(k)});
    }
    std::string why;
    const bool ok = pkg::writePack(out, in, nullptr, why);
    if (!ok) std::printf("        writePack: %s\n", why.c_str());
    return ok;
}

static void mounting(const fs::path& tmp) {
    std::printf("-- packed and loose, through one mount --\n");
    const fs::path root = tmp / "game";
    const fs::path src = tmp / "src";
    CHECK(pack(root / "packs" / "shared.epak",
               {{".cache/shaders/standard.cshader", "SHADER"}, {"input.json", "{\"a\":1}"},
                {"assets/audio/theme.wav", std::string(100000, 'w')}},
               src),
          "a shared pack");
    CHECK(pack(root / "packs" / "level-main.epak", {{".cache/scenes/main.cooked", "SCENE"}}, src), "a level pack");
    writeFile(root / "project.json", "{\"name\":\"G\"}");
    writeFile(root / ".cache" / "shaders" / "loose.cshader", "LOOSE");
    writeFile(tmp / "outside.txt", "OUTSIDE");

    content::Mount m;
    std::string why;
    CHECK(m.mountRoot(root, why) && m.packed() && m.packCount() == 2, "the root mounts with its two packs (%s)",
          why.c_str());
    std::string s;
    CHECK(m.readText(root / ".cache" / "scenes" / "main.cooked", s) && s == "SCENE", "a packed file reads by its path");
    CHECK(m.readText(root / "project.json", s) && s == "{\"name\":\"G\"}", "a loose file under the root still reads");
    CHECK(m.readText(tmp / "outside.txt", s) && s == "OUTSIDE", "a path outside the root reads from disk, as before");
    CHECK(m.exists(root / "input.json") && m.exists(root / ".cache/shaders/loose.cshader") &&
              !m.exists(root / "nope.json"),
          "exists() sees packed and loose, and not what is in neither");
    CHECK(m.readText(root / "." / ".cache" / "scenes" / ".." / "scenes" / "main.cooked", s) && s == "SCENE",
          "a path with . and .. finds the same entry");

    const auto shaders = m.list(root / ".cache" / "shaders", ".cshader");
    CHECK(shaders.size() == 2 && shaders[0].filename() == "loose.cshader" && shaders[1].filename() == "standard.cshader",
          "a folder lists packed and loose files together, sorted (%zu)", shaders.size());
    CHECK(m.list(root / ".cache", ".cshader").empty(), "list() is one folder deep, not recursive");

    content::Located at;
    CHECK(m.locate(root / "assets" / "audio" / "theme.wav", at) && at.pack && at.size == 100000,
          "audio is located in its pack, for streaming");
    char buf[16];
    CHECK(m.readRange(at, 500, buf, sizeof buf) == (int64_t)sizeof buf && std::memcmp(buf, "wwwwwwwwwwwwwwww", 16) == 0,
          "...and reads by range");

    // Two packs claiming one path: refused, nothing mounted.
    CHECK(pack(root / "packs" / "level-other.epak", {{".cache/scenes/main.cooked", "OTHER"}}, tmp / "src2"),
          "a third pack that repeats a path");
    content::Mount dup;
    CHECK(!dup.mountRoot(root, why) && why.find(".cache/scenes/main.cooked") != std::string::npos && !dup.packed(),
          "two packs holding one path are refused, naming it (%s)", why.c_str());
    fs::remove(root / "packs" / "level-other.epak");

    // A damaged entry is refused when read; a damaged table refuses the mount.
    const fs::path level = root / "packs" / "level-main.epak";
    const auto size = fs::file_size(level);
    auto poke = [&](uint64_t at) {
        std::fstream f(level, std::ios::in | std::ios::out | std::ios::binary);
        f.seekg((std::streamoff)at);
        const char c = (char)f.get();
        f.seekp((std::streamoff)at);
        f.put((char)(c ^ 0x5a));
    };
    poke(64 + 2);   // inside the first blob
    content::Mount entry;
    why.clear();
    CHECK(entry.mountRoot(root, why) && !entry.readText(root / ".cache/scenes/main.cooked", s, &why) && !why.empty(),
          "a damaged entry mounts and is refused when read (%s)", why.c_str());
    poke(64 + 2);
    poke(size - 5);  // inside the table of contents, at the end
    content::Mount bad;
    why.clear();
    CHECK(!bad.mountRoot(root, why) && !bad.packed() && !why.empty(), "a damaged table refuses the mount (%s)",
          why.c_str());

    // No packs: development, everything from disk.
    const fs::path dev = tmp / "dev";
    writeFile(dev / ".cache" / "scenes" / "main.cooked", "DEV");
    content::Mount d;
    CHECK(d.mountRoot(dev, why) && !d.packed() && d.readText(dev / ".cache/scenes/main.cooked", s) && s == "DEV",
          "a project with no packs reads loose files: development is unchanged");
}

static void userFolder(const fs::path& tmp) {
    std::printf("-- the folder the game writes to --\n");
    const content::GameIdentity id = content::gameIdentity(
        R"({"name":"Last Rotor","build":{"appId":"com.studio.lastrotor","company":"Studio","name":"Last Rotor"}})");
    CHECK(id.appId == "com.studio.lastrotor" && id.company == "Studio" && id.name == "Last Rotor",
          "the identity comes from project.json \"build\"");
    CHECK(content::gameIdentity("{\"name\":\"Plain\"}").name == "Plain" && content::gameIdentity("not json").appId.empty(),
          "with no build block, the project's name; unreadable text, nothing");

    const fs::path project = tmp / "proj";
    CHECK(content::userFolder(project, false, id) == project / ".cache" / "user",
          "in development: <project>/.cache/user, never a player's real folder");
    const fs::path shipped = content::userFolder(project, true, id);
#if defined(__APPLE__)
    CHECK(shipped.generic_string().find("/Library/Application Support/com.studio.lastrotor") != std::string::npos,
          "shipped on macOS: ~/Library/Application Support/<appId> (%s)", shipped.string().c_str());
#elif defined(_WIN32)
    CHECK(shipped.generic_string().find("/Studio/Last Rotor") != std::string::npos,
          "shipped on Windows: %%LOCALAPPDATA%%\\<company>\\<name> (%s)", shipped.string().c_str());
#else
    CHECK(shipped.generic_string().find("/com.studio.lastrotor") != std::string::npos,
          "shipped on Linux: $XDG_DATA_HOME/<appId> (%s)", shipped.string().c_str());
#endif
    CHECK(shipped.string().find(project.string()) == std::string::npos, "a shipped game's folder is not in its package");
    const content::GameIdentity evil{"../../etc", "a/b", ".."};
    const fs::path e = content::userFolder(project, true, evil);
    CHECK(e.generic_string().find("/../") == std::string::npos && e.filename() != "..",
          "an identity cannot climb out of the user folder (%s)", e.string().c_str());
}

int main() {
    const fs::path tmp = fs::temp_directory_path() / ("content_mount_test_" + std::to_string(engine::os::processId()));
    fs::remove_all(tmp);
    fs::create_directories(tmp);
    mounting(tmp);
    userFolder(tmp);
    std::error_code ec;
    fs::remove_all(tmp, ec);
    if (g_failures) {
        std::printf("\ncontent_mount_test: %d check(s) FAILED\n", g_failures);
        return 1;
    }
    std::printf("\ncontent_mount_test: all checks passed\n");
    return 0;
}
