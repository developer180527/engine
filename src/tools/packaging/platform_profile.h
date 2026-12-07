#pragma once
// ── Platform profiles and a project's build settings (WO-127) ───────────────
// docs/architecture/build-pipeline.md §1. A profile
// (platforms/<id>.platform.json) is what a platform requires of a package; the
// project's "build" block is what the game wants; resolveTarget joins them
// into the one Target every stage reads, or refuses by name.
//
// Policy only. Nothing here runs a tool: steps (packaging/steps/) do that.

#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace pkg {

// ── OS versions ─────────────────────────────────────────────────────────────
// "13.0", "10.0.19045", "26" (an Android API level), "glibc-2.31": an optional
// alphabetic prefix and dot-separated numbers. Versions compare part by part,
// a missing part counting as 0, and only within one prefix.
struct OsVersion {
    std::string prefix;
    std::vector<unsigned> parts;
    std::string text() const;
};
bool parseOsVersion(const std::string& s, OsVersion& out);
// <0, 0, >0. Different prefixes are not comparable: false, and `cmp` unset.
bool compareOsVersion(const OsVersion& a, const OsVersion& b, int& cmp);

// ── Profiles ────────────────────────────────────────────────────────────────
struct Rule {
    std::string id, kind, text, source, checked;   // kind: mandated | recommended | chosen
    nlohmann::json value;                           // what preflight checks, when it checks one
};
struct Channel {
    std::string name;
    std::string status;                  // "" (built) or "not-built"
    std::vector<std::string> needs;      // requirement names (knownRequirements())
    std::string package;                 // a package step this channel uses instead of the default
};
struct Profile {
    std::string id, status, family;      // status: target | not-built
    std::vector<std::string> archsSupported, archsDefault;
    std::string minOsDefault, minOsFloor, minOsKind, minOsWhy;
    std::vector<std::string> minOsAppliesTo;
    std::string layoutStep;
    nlohmann::json layout;               // the layout block, for the layout step
    std::string userDir;
    std::string signStep, signIdentity, signFallback;
    std::vector<std::string> packageSteps;
    std::string packageDefault;
    std::vector<std::string> verify;
    std::map<std::string, Channel> channels;
    std::string defaultChannel = "local";
    std::vector<Rule> rules;

    const Rule* rule(const std::string& id) const;
};

// Every step a profile may name. Known is not built: a profile naming a step
// this engine_build does not implement validates, and building for it is
// refused by name at preflight (builtSteps()).
const std::set<std::string>& knownSteps();
const std::set<std::string>& knownRequirements();

// JSON with whole-line and trailing // comments (the profiles carry their
// sources in comments). False and `why` on a parse error.
bool parseJsonWithComments(const std::string& text, nlohmann::json& out, std::string& why);

bool profileFromJson(const nlohmann::json& j, Profile& out, std::string& why);
bool loadProfile(const std::filesystem::path& file, Profile& out, std::string& why);
// Every *.platform.json in `dir`, by id; the file must be named <id>.platform.json.
bool loadProfiles(const std::filesystem::path& dir, std::map<std::string, Profile>& out, std::string& why);

// ── A project's build settings ──────────────────────────────────────────────
// project.json:
//   "build": {
//     "appId": "com.studio.game", "name": "The Game", "version": "1.2.0",
//     "executable": "TheGame", "company": "Studio", "icon": "assets/icon.png",
//     "platforms": { "macos": { "minOs": "13.0", "archs": ["arm64"], "channel": "local" } }
//   }
// Every field is optional; defaults come from the project's "name".
struct PlatformSettings {
    std::string minOs, channel;
    std::vector<std::string> archs;
};
struct BuildSettings {
    std::string appId, name, version, executable, company, icon;
    std::map<std::string, PlatformSettings> platforms;
};
bool buildSettingsFromProject(const nlohmann::json& projectJson, BuildSettings& out, std::string& why);

// ── The target: profile + settings, checked ─────────────────────────────────
struct Target {
    const Profile* profile = nullptr;
    std::string platform, channel;
    OsVersion minOs;
    std::vector<std::string> archs;
    std::vector<std::string> packageSteps;   // the channel's, else the profile's default
};
// Refusals name the rule or the field: a min OS below the floor, an arch the
// platform does not support, a channel the profile does not have or has not
// built, a profile that is not a target yet.
bool resolveTarget(const Profile& p, const BuildSettings& s, Target& out, std::string& why);

}  // namespace pkg
