// data_bad_input_test — hand-edited files the engine reads, made hostile
// (BUG-0118). Found by an adversarial pass over project.json, .scene files and
// the asset folder (2026-12-03); each of these crashed or was undefined:
//   1. a number too big for its integer: "id": 1e300 in a scene, "version":
//      1e30 or "shadowResolution": 1e20 in project.json. Converting such a
//      double to an integer is undefined (UBSan reported it; a plain build
//      read whatever the CPU gave). shadowResolution -1 became 8192, the most
//      expensive setting, through a wrap to unsigned.
//   2. a scene nested 100000 levels deep: parsed, then the loader's copy of
//      the tree overflowed the stack (ASan; SIGSEGV in a plain build)
//   3. a symlink loop in assets/: the scan threw out of the walk, which took
//      engine_cook, the player and the editor down with it
// The undefined conversions are proven red under UBSan (the asan lane); the
// rest fail in any build.
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>

#include <nlohmann/json.hpp>
#include <assetlib/asset_registry.h>

#include "core/json_read.h"
#include "project/project_context.h"
#include "scene/component_schema.h"

namespace fs = std::filesystem;
using EntitySerde::JsonValue;
using EntitySerde::CborValue;

static int g_bad = 0;
#define CHECK(c, ...) do { std::printf((c) ? "  ok    " : "  FAIL  "); std::printf(__VA_ARGS__); \
                           std::printf("\n"); if (!(c)) ++g_bad; } while (0)

static void write(const fs::path& p, const std::string& text) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << text;
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("data_bad_input_test\n");
    const fs::path work = fs::current_path() / "data_bad_input_work";
    std::error_code ec;
    fs::remove_all(work, ec);

    {   // 1a. A scene's numbers, through both readers (JSON in the editor, CBOR
        //     in the player); they must agree, as the parity fuzzer requires.
        const auto big = nlohmann::json::parse("1e300"), small = nlohmann::json::parse("-1e300");
        const JsonValue jb{&big}, js{&small};
        CHECK(jb.number<int>() == std::numeric_limits<int>::max(), "JSON 1e300 as int: INT_MAX");
        CHECK(js.number<int>() == std::numeric_limits<int>::min(), "JSON -1e300 as int: INT_MIN");
        CHECK(jb.number<uint64_t>() == std::numeric_limits<uint64_t>::max(), "JSON 1e300 as u64: its max");
        CHECK(js.number<uint64_t>() == 0, "JSON -1e300 as u64: 0");
        CHECK(jb.number<double>() == 1e300, "as a double it is unchanged");
        const auto cb = nlohmann::json::to_cbor(big), cs = nlohmann::json::to_cbor(small);
        const CborValue vb(cb.data(), cb.size(), 0), vs(cs.data(), cs.size(), 0);
        CHECK(vb.number<int>() == jb.number<int>() && vs.number<int>() == js.number<int>() &&
              vb.number<uint64_t>() == jb.number<uint64_t>() && vs.number<uint64_t>() == js.number<uint64_t>(),
              "the CBOR reader gives the same answers");
        const auto fine = nlohmann::json::parse("42.75");
        CHECK(JsonValue{&fine}.number<int>() == 42, "an ordinary float still truncates: 42.75 is 42");
    }
    {   // 1b. project.json's numbers.
        const fs::path p = work / "proj";
        write(p / "project.json",
              R"({"name":"t","version":1e30,"graphics":{"shadowResolution":1e20}})");
        ProjectContext a = ProjectContext::load(p);
        CHECK(a.version == 1000000000, "version 1e30 is clamped (%d)", a.version);
        CHECK(a.graphics.shadowResolution == 8192, "shadowResolution 1e20 is the largest, 8192 (%u)",
              a.graphics.shadowResolution);
        write(p / "project.json", R"({"name":"t","graphics":{"shadowResolution":-1}})");
        ProjectContext b = ProjectContext::load(p);
        CHECK(b.graphics.shadowResolution == 256, "shadowResolution -1 is the smallest, 256, not a wrap to 8192 (%u)",
              b.graphics.shadowResolution);
        write(p / "project.json", R"({"name":"t","graphics":{"vsync":false}})");
        ProjectContext v = ProjectContext::load(p);
        CHECK(!v.graphics.vsync && b.graphics.vsync, "graphics.vsync is read, and is on by default");
        v.save();
        CHECK(!ProjectContext::load(p).graphics.vsync, "and survives a save");
    }
    {   // 2. Nesting.
        std::string deep(100000, '['); deep += std::string(100000, ']');
        bool threw = false;
        try { (void)jsonread::parseBounded(deep); }
        catch (const nlohmann::json::parse_error&) { threw = true; }
        CHECK(threw, "100000 levels deep is refused with a parse_error");
        std::string ok(200, '['); ok += std::string(200, ']');
        bool parsed = false;
        try { parsed = jsonread::parseBounded(ok).is_array(); } catch (...) {}
        CHECK(parsed, "200 levels parse");
        const auto scene = jsonread::parseBounded(std::string(R"({"entities":[{"id":1}]})"));
        CHECK(scene["entities"][0]["id"] == 1, "an ordinary scene parses as before");
    }
    {   // 2b. project.json nested that deep, under each key whose value is kept
        //     (copied, so recursive): refused as any bad project.json, no crash.
        const std::string deep = std::string(100000, '[') + std::string(100000, ']');
        for (const char* key : {"extensions", "providers", "rhi", "kits"}) {
            const fs::path p = work / "deep";
            write(p / "project.json", std::string(R"({"name":"t",")") + key + "\":" + deep + "}");
            const ProjectContext c = ProjectContext::load(p);
            CHECK(c.extensions.raw.is_null() && c.providers.raw.is_null() && c.rhi.is_null(),
                  "project.json with 100000 levels under \"%s\" is not read", key);
        }
    }
    {   // 3. The asset scan.
        const fs::path root = work / "scan";
        write(root / "assets" / "a.png", "not really a png");
        fs::create_symlink("loop.png", root / "assets" / "loop.png", ec);   // points at itself
        CHECK(!ec, "a self-referencing symlink made");
        assetlib::AssetRegistry reg;
        CHECK(reg.open(root / ".cache" / "registry.db"), "registry opens");
        bool threw = false;
        try { reg.scan(root / "assets", root); } catch (const std::exception& e) {
            threw = true; std::printf("  (threw: %s)\n", e.what());
        }
        CHECK(!threw, "the scan walks past a symlink loop");
        CHECK(reg.findBySourcePath("assets/a.png").has_value(), "and still registers the ordinary file");
    }
    fs::remove_all(work, ec);
    std::printf(g_bad ? "FAILED (%d)\n" : "PASSED (%d failures)\n", g_bad);
    return g_bad ? 1 : 0;
}
