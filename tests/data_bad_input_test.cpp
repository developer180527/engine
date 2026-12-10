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
    {   // 1c. project.json not what it should be: refused by name, the rest still
        //     read, and never saved over (WO-107).
        const fs::path p = work / "refuse";
        auto loaded = [&](const std::string& text) {
            write(p / "project.json", text);
            return ProjectContext::load(p);
        };
        auto names = [](const ProjectContext& c, const char* what) {
            return c.errorText().find(what) != std::string::npos &&
                   c.errorText().find("project.json") != std::string::npos;
        };
        CHECK(names(loaded(""), "not JSON"), "an empty project.json is refused, naming the file: %s",
              loaded("").errorText().c_str());
        CHECK(names(loaded("{ nope"), "not JSON"), "one that is not JSON is refused");
        CHECK(names(loaded("[1, 2]"), "not a JSON object"), "one that is not an object is refused");
        const ProjectContext v = loaded(R"({"version": "2", "graphics": {"shadowResolution": 1024},
            "kits": [{"name": "a", "module": "a.so"}], "extensions": {"required": ["x"]}})");
        CHECK(names(v, "\"version\" is a string") && v.errors.size() == 1,
              "\"version\": \"2\" is refused by its key: %s", v.errorText().c_str());
        CHECK(v.graphics.shadowResolution == 1024 && v.kits.size() == 1 && v.extensions.required.size() == 1,
              "and every key after it is still read: graphics, kits, extensions");
        const ProjectContext fps = loaded(R"({"graphics": {"maxFps": "60"}})");
        CHECK(names(fps, "\"graphics.maxFps\" is a string"), "\"maxFps\": \"60\" is refused by its key: %s",
              fps.errorText().c_str());
        const ProjectContext k = loaded(R"({"kits": [{"name": "a", "module": 42}, {"name": "b", "module": "b.so"}]})");
        CHECK(names(k, "\"kits[0].module\" is a number"), "a kit's \"module\": 42 is refused by its key: %s",
              k.errorText().c_str());
        CHECK(k.kits.size() == 1 && k.kits[0].name == "b", "and the kits after it are still read");
        CHECK(names(loaded(R"({"graphics": 7})"), "\"graphics\" is a number"), "a block that is not an object is refused");
        const ProjectContext fine = loaded(R"({"maxFPS": 60, "graphics": {"maxFps": -5, "shadowResolution": 3000}})");
        CHECK(fine.errors.empty() && fine.graphics.maxFps == 0 && fine.graphics.shadowResolution == 2048,
              "an unknown key and clamped values are warnings, not refusals (%s)", fine.errorText().c_str());
        const std::string bad = R"({"name": "mine", "version": "2", "custom": {"kept": true}})";
        ProjectContext s = loaded(bad);
        s.name = "other";
        CHECK(!s.save(), "a project.json with errors is not saved over");
        std::ifstream in(p / "project.json");
        const std::string after((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        CHECK(after == bad, "and the file is as it was written");
        ProjectContext ok = loaded(R"({"name": "mine"})");
        write(p / "project.json", "{ hand-edited, broken");
        CHECK(!ok.save(), "nor is one that became unreadable since it was loaded");
        const fs::path none = work / "not_a_project";
        fs::create_directories(none);
        const ProjectContext n = ProjectContext::load(none);
        CHECK(!n.errors.empty() && !fs::exists(none / "project.json") && !fs::exists(none / "assets"),
              "a directory without project.json is refused, and not made into a project");
        CHECK(ProjectContext::findUp(p / "a" / "b") == fs::weakly_canonical(p) || ProjectContext::findUp(p / "a" / "b") == p,
              "findUp finds the nearest project.json above");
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
    {
        std::printf("-- a save with a string that is not UTF-8 (WO-110)\n");
        // A kit can write a FIXED_STRING in place, past the C API's check; the
        // save must still be written, the bad byte as U+FFFD.
        const nlohmann::json j = {{"name", std::string("ok\xC3\x28")}};
        std::string text;
        bool threw = false;
        try { text = jsonread::dumpSaved(j, 2, "the test's file"); } catch (const std::exception&) { threw = true; }
        CHECK(!threw && text.find("\xEF\xBF\xBD") != std::string::npos, "saved, the bad byte as U+FFFD");
        CHECK(jsonread::dumpSaved({{"a", "b"}}, -1, "x") == "{\"a\":\"b\"}", "UTF-8 is saved as dump() writes it");
    }
    fs::remove_all(work, ec);
    std::printf(g_bad ? "FAILED (%d)\n" : "PASSED (%d failures)\n", g_bad);
    return g_bad ? 1 : 0;
}
