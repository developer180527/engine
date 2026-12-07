// ── platform_profile_test — each platform's rules, read and refused by name ──
//
// The build pipeline keeps what a platform requires in data
// (src/tools/packaging/platforms/<p>.platform.json) so a policy change is a
// data edit (docs/architecture/build-pipeline.md). Data nobody checks drifts,
// so the loader refuses what engine_build could not honour, each by name: an
// unknown step, a rule with no source or date, a secret written into the file,
// a min OS below the floor (WO-127).
//
//   platform_profile_test <src/tools/packaging/platforms>
#include <cstdio>
#include <string>

#include <nlohmann/json.hpp>

#include "tools/packaging/platform_profile.h"

static int g_failures = 0;
#define CHECK(cond, ...) do {                                          \
    if (!(cond)) { std::printf("  FAIL  " __VA_ARGS__);                \
                   std::printf("\n"); ++g_failures; }                  \
    else { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); }   \
} while (0)

using nlohmann::json;
namespace fs = std::filesystem;

// The smallest profile the loader accepts; each case breaks one thing.
static json minimal() {
    return json::parse(R"({
      "schema": 1, "id": "testos", "status": "target", "family": "test",
      "archs": { "supported": ["arm64", "x86_64"], "default": ["arm64"] },
      "minOs": { "default": "13.0", "floor": "11.0", "kind": "chosen", "why": "the test floor",
                 "appliesTo": [] },
      "layout": { "step": "flat-folder", "executable": "{executable}", "libraries": "lib", "content": "content" },
      "userDir": "~/x",
      "sign": { "step": "none" },
      "package": { "steps": ["zip"], "default": "zip" },
      "verify": ["packs-intact"],
      "defaultChannel": "local",
      "channels": { "local": {}, "store": { "status": "not-built" } },
      "rules": [
        { "id": "testos.a-rule", "kind": "mandated", "text": "t",
          "source": "https://example.com/rule", "checked": "2026-12-07" }
      ]
    })");
}

static bool refuses(const json& j, const std::string& expect, const char* what) {
    pkg::Profile p;
    std::string why;
    const bool ok = pkg::profileFromJson(j, p, why);
    const bool named = !ok && why.find(expect) != std::string::npos;
    CHECK(named, "%s is refused naming \"%s\" (got: %s)", what, expect.c_str(), ok ? "accepted" : why.c_str());
    return named;
}

static void schema() {
    std::printf("-- a profile is refused by name --\n");
    {
        pkg::Profile p;
        std::string why;
        CHECK(pkg::profileFromJson(minimal(), p, why), "the minimal profile loads (%s)", why.c_str());
        CHECK(p.defaultChannel == "local" && p.channels.count("store") && p.channels["store"].status == "not-built",
              "its channels and default channel are read");
        CHECK(p.rule("testos.a-rule") && p.rule("testos.a-rule")->kind == "mandated", "its rule is found by id");
    }
    json j = minimal(); j["schema"] = 2;
    refuses(j, "\"schema\" is not 1", "a newer schema");
    j = minimal(); j["layout"]["step"] = "teleport";
    refuses(j, "the step 'teleport'", "an unknown layout step");
    j = minimal(); j["verify"].push_back("vibes-check");
    refuses(j, "the step 'vibes-check'", "an unknown verify step");
    j = minimal(); j["rules"][0].erase("source");
    refuses(j, "no https source or no checked date", "a mandated rule with no source");
    j = minimal(); j["rules"][0]["checked"] = "last week";
    refuses(j, "no https source or no checked date", "a mandated rule with no checked date");
    j = minimal(); j["rules"][0]["source"] = "http://example.com";
    refuses(j, "no https source", "a rule whose source is not https");
    j = minimal(); j["rules"][0]["id"] = "otheros.rule";
    refuses(j, "is not named testos.<name>", "a rule named for another platform");
    j = minimal(); j["rules"].push_back(j["rules"][0]);
    refuses(j, "rule testos.a-rule twice", "a duplicate rule");
    j = minimal(); j["minOs"]["default"] = "10.15";
    refuses(j, "is below its floor 11.0", "a default min OS below the floor");
    j = minimal(); j["minOs"]["default"] = "glibc-2.31";
    refuses(j, "different kinds of version", "a min OS of another kind than its floor");
    j = minimal(); j["sign"] = {{"step", "codesign"}, {"identity", "Developer ID Application: Someone"}};
    refuses(j, "must name a secret", "a signing identity written into the profile");
    j = minimal(); j["package"]["default"] = "dmg";
    refuses(j, "is not one of its steps", "a package default that is not a step");
    j = minimal(); j["channels"]["store"]["requires"] = {"a-blessing"};
    refuses(j, "requires 'a-blessing'", "a channel requirement no engine_build knows");
    j = minimal(); j["defaultChannel"] = "steam";
    refuses(j, "the default channel 'steam'", "a default channel that is not listed");
    j = minimal(); j["archs"]["default"] = {"riscv64"};
    refuses(j, "the default arch 'riscv64'", "a default arch that is not supported");
    j = minimal(); j["status"] = "maybe";
    refuses(j, "\"status\" is 'maybe'", "an unknown status");
    {
        json c;
        std::string why;
        CHECK(pkg::parseJsonWithComments("// a comment\n{ \"a\": 1 } // and another\n", c, why) && c["a"] == 1,
              "profiles may carry // comments");
    }
}

static void realProfiles(const fs::path& dir) {
    std::printf("-- the shipped profiles --\n");
    std::map<std::string, pkg::Profile> all;
    std::string why;
    CHECK(pkg::loadProfiles(dir, all, why), "every profile in %s loads (%s)", dir.string().c_str(), why.c_str());
    for (const char* id : {"macos", "windows", "linux", "ios", "android"})
        CHECK(all.count(id), "there is a %s profile", id);
    for (const char* id : {"macos", "windows", "linux"})
        CHECK(all.count(id) && all[id].status == "target" && all[id].channels.count("local") &&
                  all[id].defaultChannel == "local",
              "%s is a target, and builds for this machine (local) by default", id);
    for (const char* id : {"ios", "android"})
        CHECK(all.count(id) && all[id].status == "not-built", "%s is listed and not built yet", id);
    if (all.count("macos")) {
        const pkg::Profile& m = all["macos"];
        CHECK(m.layoutStep == "apple-bundle" && m.signStep == "codesign" && m.signIdentity.rfind("secret:", 0) == 0,
              "macOS: an app bundle, codesign, the identity a secret");
        CHECK(m.channels.at("direct").needs == std::vector<std::string>{"notarize"},
              "macOS: shipping direct needs notarization");
    }
}

static void settingsAndTargets(const fs::path& dir) {
    std::printf("-- project.json \"build\" and the target --\n");
    std::map<std::string, pkg::Profile> all;
    std::string why;
    if (!pkg::loadProfiles(dir, all, why)) return;

    pkg::BuildSettings s;
    CHECK(pkg::buildSettingsFromProject(json{{"name", "Last Rotor!"}}, s, why), "a project with no \"build\" block builds");
    CHECK(s.name == "Last Rotor!" && s.executable == "LastRotor" && s.appId == "com.example.lastrotor" &&
              s.version == "0.1.0",
          "the defaults come from the project's name (%s, %s, %s)", s.executable.c_str(), s.appId.c_str(),
          s.version.c_str());
    CHECK(!pkg::buildSettingsFromProject(json{{"build", {{"appId", "not an id"}}}}, s, why) &&
              why.find("reverse-DNS") != std::string::npos,
          "a bad app id is refused (%s)", why.c_str());
    CHECK(!pkg::buildSettingsFromProject(json{{"build", {{"version", "1.2.3.4"}}}}, s, why) &&
              why.find("up to three numbers") != std::string::npos,
          "a four-part version is refused (%s)", why.c_str());
    CHECK(!pkg::buildSettingsFromProject(json{{"build", {{"executable", "../evil"}}}}, s, why),
          "an executable name with a path in it is refused (%s)", why.c_str());

    auto target = [&](const json& build, const std::string& platform, pkg::Target& t) {
        pkg::BuildSettings bs;
        std::string w;
        if (!pkg::buildSettingsFromProject(json{{"name", "G"}, {"build", build}}, bs, w)) { why = w; return false; }
        const bool ok = pkg::resolveTarget(all.at(platform), bs, t, w);
        why = w;
        return ok;
    };
    pkg::Target t;
    CHECK(target(json::object(), "macos", t) && t.minOs.text() == all["macos"].minOsDefault && t.channel == "local" &&
              t.archs == all["macos"].archsDefault,
          "macOS with nothing set: the profile's min OS, archs and the local channel (%s)", why.c_str());
    CHECK(target(json{{"platforms", {{"macos", {{"minOs", "14.2"}, {"archs", {"arm64", "x86_64"}}}}}}}, "macos", t) &&
              t.minOs.text() == "14.2" && t.archs.size() == 2,
          "a project's own min OS and archs are taken");
    CHECK(!target(json{{"platforms", {{"macos", {{"minOs", "10.13"}}}}}}, "macos", t) &&
              why.find("below macos's floor") != std::string::npos && why.find(all["macos"].minOsWhy) != std::string::npos,
          "a min OS below the floor is refused, with the floor's reason (%s)", why.c_str());
    CHECK(!target(json{{"platforms", {{"macos", {{"minOs", "glibc-2.31"}}}}}}, "macos", t),
          "a min OS of another platform's kind is refused (%s)", why.c_str());
    CHECK(!target(json{{"platforms", {{"macos", {{"archs", {"ppc"}}}}}}}, "macos", t) &&
              why.find("does not support 'ppc'") != std::string::npos,
          "an arch the platform does not support is refused (%s)", why.c_str());
    CHECK(!target(json{{"platforms", {{"macos", {{"channel", "mac-app-store"}}}}}}, "macos", t) &&
              why.find("not built yet") != std::string::npos,
          "a channel that is not built is refused by name (%s)", why.c_str());
    CHECK(!target(json{{"platforms", {{"macos", {{"channel", "itch"}}}}}}, "macos", t),
          "an unknown channel is refused (%s)", why.c_str());
    CHECK(!target(json::object(), "ios", t) && why.find("not built yet") != std::string::npos,
          "a platform that is not built is refused (%s)", why.c_str());
    CHECK(target(json::object(), "linux", t) && t.minOs.prefix == "glibc", "linux's min OS is a glibc version");
}

static void versions() {
    std::printf("-- OS versions --\n");
    pkg::OsVersion a, b, g;
    int cmp = 0;
    CHECK(pkg::parseOsVersion("13.0", a) && pkg::parseOsVersion("13.0.1", b) && pkg::compareOsVersion(a, b, cmp) &&
              cmp < 0,
          "13.0 < 13.0.1");
    CHECK(pkg::parseOsVersion("10.0.19045", a) && pkg::parseOsVersion("10.0.22631", b) &&
              pkg::compareOsVersion(a, b, cmp) && cmp < 0,
          "Windows builds compare as numbers");
    CHECK(pkg::parseOsVersion("glibc-2.4", a) && pkg::parseOsVersion("glibc-2.31", b) &&
              pkg::compareOsVersion(a, b, cmp) && cmp < 0,
          "glibc 2.4 < 2.31 (numbers, not text)");
    CHECK(pkg::parseOsVersion("glibc-2.31", g) && pkg::parseOsVersion("13.0", a) && !pkg::compareOsVersion(g, a, cmp),
          "versions of different kinds do not compare");
    CHECK(!pkg::parseOsVersion("thirteen", a) && !pkg::parseOsVersion("", a) && !pkg::parseOsVersion("13.", a),
          "nonsense does not read as a version");
}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::printf("usage: platform_profile_test <platforms-dir>\n");
        return 2;
    }
    schema();
    realProfiles(argv[1]);
    settingsAndTargets(argv[1]);
    versions();
    if (g_failures) {
        std::printf("\nplatform_profile_test: %d check(s) FAILED\n", g_failures);
        return 1;
    }
    std::printf("\nplatform_profile_test: all checks passed\n");
    return 0;
}
