#include "tools/packaging/platform_profile.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <regex>
#include <sstream>

namespace fs = std::filesystem;

namespace pkg {

// ── OS versions ─────────────────────────────────────────────────────────────
std::string OsVersion::text() const {
    std::string s = prefix.empty() ? "" : prefix + "-";
    for (size_t i = 0; i < parts.size(); ++i) s += (i ? "." : "") + std::to_string(parts[i]);
    return s;
}

bool parseOsVersion(const std::string& s, OsVersion& out) {
    out = {};
    size_t i = 0;
    while (i < s.size() && std::isalpha((unsigned char)s[i])) out.prefix += s[i++];
    if (!out.prefix.empty()) {
        if (i >= s.size() || s[i] != '-') return false;
        ++i;
    }
    if (i >= s.size()) return false;
    while (i < s.size()) {
        if (!std::isdigit((unsigned char)s[i])) return false;
        unsigned long v = 0;
        size_t digits = 0;
        while (i < s.size() && std::isdigit((unsigned char)s[i])) {
            v = v * 10 + (unsigned)(s[i++] - '0');
            if (++digits > 9) return false;
        }
        out.parts.push_back((unsigned)v);
        if (i < s.size()) {
            if (s[i] != '.' || i + 1 >= s.size()) return false;
            ++i;
        }
    }
    return out.parts.size() <= 4;
}

bool compareOsVersion(const OsVersion& a, const OsVersion& b, int& cmp) {
    if (a.prefix != b.prefix) return false;
    const size_t n = std::max(a.parts.size(), b.parts.size());
    for (size_t i = 0; i < n; ++i) {
        const unsigned x = i < a.parts.size() ? a.parts[i] : 0;
        const unsigned y = i < b.parts.size() ? b.parts[i] : 0;
        if (x != y) { cmp = x < y ? -1 : 1; return true; }
    }
    cmp = 0;
    return true;
}

// ── Profiles ────────────────────────────────────────────────────────────────
const Rule* Profile::rule(const std::string& id) const {
    for (const Rule& r : rules)
        if (r.id == id) return &r;
    return nullptr;
}

const std::set<std::string>& knownSteps() {
    static const std::set<std::string> k = {
        // layout
        "apple-bundle", "flat-folder", "xcode-project", "gradle-project",
        // sign
        "codesign", "signtool", "xcodebuild", "gradle", "none",
        // package
        "zip", "dmg", "tar.gz", "ipa", "aab", "universal-apk",
        // verify
        "codesign-strict", "minos-matches", "runs-from-root-cwd", "runs-from-other-cwd",
        "bundle-unchanged-after-run", "packs-intact", "authenticode", "manifest-embedded",
        "max-glibc", "rpath-origin",
    };
    return k;
}

const std::set<std::string>& knownRequirements() {
    static const std::set<std::string> k = {
        "notarize", "signed", "app-sandbox", "mas-certificate", "productbuild-pkg",
        "privacy-manifest", "sdk-floor", "msix-or-msixvc", "built-in-sniper-sdk",
        "desktop-entry", "icon", "appstream-metadata", "target-sdk", "asset-pack-limits",
    };
    return k;
}

bool parseJsonWithComments(const std::string& text, nlohmann::json& out, std::string& why) {
    try {
        out = nlohmann::json::parse(text, nullptr, /*allow_exceptions=*/true, /*ignore_comments=*/true);
        return true;
    } catch (const std::exception& e) {
        why = e.what();
        return false;
    }
}

namespace {

bool strings(const nlohmann::json& j, const char* key, std::vector<std::string>& out,
             std::string& why, bool required) {
    const auto it = j.find(key);
    if (it == j.end()) {
        if (required) why = std::string("no \"") + key + "\"";
        return !required;
    }
    if (!it->is_array()) { why = std::string("\"") + key + "\" is not a list"; return false; }
    for (const auto& v : *it) {
        if (!v.is_string() || v.get<std::string>().empty()) {
            why = std::string("\"") + key + "\" holds something that is not a name";
            return false;
        }
        out.push_back(v.get<std::string>());
    }
    return true;
}

bool str(const nlohmann::json& j, const char* key, std::string& out, std::string& why, bool required) {
    const auto it = j.find(key);
    if (it == j.end()) {
        if (required) why = std::string("no \"") + key + "\"";
        return !required;
    }
    if (!it->is_string()) { why = std::string("\"") + key + "\" is not a string"; return false; }
    out = it->get<std::string>();
    if (required && out.empty()) { why = std::string("\"") + key + "\" is empty"; return false; }
    return true;
}

bool step(const std::string& name, const char* where, std::string& why) {
    if (knownSteps().count(name)) return true;
    why = std::string(where) + " names the step '" + name + "', which no engine_build knows";
    return false;
}

// "2026-12-07": a real calendar day is not checked, the shape is.
bool isDate(const std::string& s) {
    static const std::regex re(R"(^\d{4}-\d{2}-\d{2}$)");
    return std::regex_match(s, re);
}

}  // namespace

bool profileFromJson(const nlohmann::json& j, Profile& out, std::string& why) {
    out = {};
    if (!j.is_object()) { why = "not an object"; return false; }
    if (j.value("schema", 0) != 1) { why = "\"schema\" is not 1"; return false; }
    if (!str(j, "id", out.id, why, true) || !str(j, "status", out.status, why, true) ||
        !str(j, "family", out.family, why, true) || !str(j, "userDir", out.userDir, why, true))
        return false;
    if (out.status != "target" && out.status != "not-built") {
        why = "\"status\" is '" + out.status + "' (target, not-built)";
        return false;
    }

    const auto archs = j.find("archs");
    if (archs == j.end() || !archs->is_object()) { why = "no \"archs\""; return false; }
    if (!strings(*archs, "supported", out.archsSupported, why, true) ||
        !strings(*archs, "default", out.archsDefault, why, true))
        return false;
    for (const std::string& a : out.archsDefault)
        if (std::find(out.archsSupported.begin(), out.archsSupported.end(), a) == out.archsSupported.end()) {
            why = "the default arch '" + a + "' is not a supported one";
            return false;
        }

    const auto mo = j.find("minOs");
    if (mo == j.end() || !mo->is_object()) { why = "no \"minOs\""; return false; }
    if (!str(*mo, "default", out.minOsDefault, why, true) || !str(*mo, "floor", out.minOsFloor, why, true) ||
        !str(*mo, "kind", out.minOsKind, why, true) || !str(*mo, "why", out.minOsWhy, why, true) ||
        !strings(*mo, "appliesTo", out.minOsAppliesTo, why, true))
        return false;
    OsVersion d, f;
    int cmp = 0;
    if (!parseOsVersion(out.minOsDefault, d) || !parseOsVersion(out.minOsFloor, f)) {
        why = "\"minOs\" has a version that does not read";
        return false;
    }
    if (!compareOsVersion(d, f, cmp)) { why = "\"minOs\" default and floor are different kinds of version"; return false; }
    if (cmp < 0) { why = "\"minOs\" default " + out.minOsDefault + " is below its floor " + out.minOsFloor; return false; }

    const auto layout = j.find("layout");
    if (layout == j.end() || !layout->is_object()) { why = "no \"layout\""; return false; }
    out.layout = *layout;
    if (!str(*layout, "step", out.layoutStep, why, true) || !step(out.layoutStep, "\"layout\"", why)) return false;

    const auto sign = j.find("sign");
    if (sign == j.end() || !sign->is_object()) { why = "no \"sign\""; return false; }
    if (!str(*sign, "step", out.signStep, why, true) || !step(out.signStep, "\"sign\"", why) ||
        !str(*sign, "identity", out.signIdentity, why, false) || !str(*sign, "fallback", out.signFallback, why, false))
        return false;
    if (!out.signIdentity.empty() && out.signIdentity.rfind("secret:", 0) != 0) {
        why = "\"sign.identity\" must name a secret (\"secret:<name>\"), never hold one";
        return false;
    }

    const auto pack = j.find("package");
    if (pack == j.end() || !pack->is_object()) { why = "no \"package\""; return false; }
    if (!strings(*pack, "steps", out.packageSteps, why, true) || !str(*pack, "default", out.packageDefault, why, true))
        return false;
    for (const std::string& s : out.packageSteps)
        if (!step(s, "\"package.steps\"", why)) return false;
    if (std::find(out.packageSteps.begin(), out.packageSteps.end(), out.packageDefault) == out.packageSteps.end()) {
        why = "\"package.default\" '" + out.packageDefault + "' is not one of its steps";
        return false;
    }

    if (!strings(j, "verify", out.verify, why, false)) return false;
    for (const std::string& s : out.verify)
        if (!step(s, "\"verify\"", why)) return false;

    const auto ch = j.find("channels");
    if (ch == j.end() || !ch->is_object() || ch->empty()) { why = "no \"channels\""; return false; }
    for (auto it = ch->begin(); it != ch->end(); ++it) {
        Channel c;
        c.name = it.key();
        if (!it->is_object()) { why = "channel '" + c.name + "' is not an object"; return false; }
        if (!str(*it, "status", c.status, why, false) || !strings(*it, "requires", c.needs, why, false) ||
            !str(*it, "package", c.package, why, false))
            return false;
        if (!c.status.empty() && c.status != "not-built") {
            why = "channel '" + c.name + "' has status '" + c.status + "' (not-built, or none)";
            return false;
        }
        for (const std::string& r : c.needs)
            if (!knownRequirements().count(r)) {
                why = "channel '" + c.name + "' requires '" + r + "', which no engine_build knows";
                return false;
            }
        if (!c.package.empty() && !step(c.package, ("channel '" + c.name + "'").c_str(), why)) return false;
        out.channels[c.name] = std::move(c);
    }
    if (!str(j, "defaultChannel", out.defaultChannel, why, false)) return false;
    if (!out.channels.count(out.defaultChannel)) {
        why = "the default channel '" + out.defaultChannel + "' is not one of its channels";
        return false;
    }

    const auto rules = j.find("rules");
    if (rules == j.end() || !rules->is_array()) { why = "no \"rules\""; return false; }
    std::set<std::string> ids;
    for (const auto& r : *rules) {
        Rule x;
        if (!r.is_object() || !str(r, "id", x.id, why, true) || !str(r, "kind", x.kind, why, true) ||
            !str(r, "text", x.text, why, true) || !str(r, "source", x.source, why, false) ||
            !str(r, "checked", x.checked, why, false)) {
            why = "a rule: " + why;
            return false;
        }
        if (x.kind != "mandated" && x.kind != "recommended" && x.kind != "chosen") {
            why = "rule " + x.id + ": kind '" + x.kind + "' (mandated, recommended, chosen)";
            return false;
        }
        // A rule the platform imposes, with nothing saying where it came from
        // or when anyone last looked, is the stale rule this file exists to stop.
        if (x.kind != "chosen" && (x.source.rfind("https://", 0) != 0 || !isDate(x.checked))) {
            why = "rule " + x.id + " is " + x.kind + " with no https source or no checked date (YYYY-MM-DD)";
            return false;
        }
        if (x.id.rfind(out.id + ".", 0) != 0) {
            why = "rule " + x.id + " is not named " + out.id + ".<name>";
            return false;
        }
        if (!ids.insert(x.id).second) { why = "rule " + x.id + " twice"; return false; }
        if (auto v = r.find("value"); v != r.end()) x.value = *v;
        out.rules.push_back(std::move(x));
    }
    return true;
}

bool loadProfile(const fs::path& file, Profile& out, std::string& why) {
    std::ifstream f(file, std::ios::binary);
    if (!f) { why = file.string() + ": cannot be read"; return false; }
    std::stringstream ss;
    ss << f.rdbuf();
    nlohmann::json j;
    if (!parseJsonWithComments(ss.str(), j, why) || !profileFromJson(j, out, why)) {
        why = file.string() + ": " + why;
        return false;
    }
    return true;
}

bool loadProfiles(const fs::path& dir, std::map<std::string, Profile>& out, std::string& why) {
    out.clear();
    std::error_code ec;
    std::vector<fs::path> files;
    for (const auto& e : fs::directory_iterator(dir, ec)) {
        const std::string n = e.path().filename().string();
        const std::string suffix = ".platform.json";
        if (n.size() > suffix.size() && n.compare(n.size() - suffix.size(), suffix.size(), suffix) == 0)
            files.push_back(e.path());
    }
    if (ec || files.empty()) { why = "no *.platform.json in " + dir.string(); return false; }
    std::sort(files.begin(), files.end());
    for (const fs::path& f : files) {
        Profile p;
        if (!loadProfile(f, p, why)) return false;
        const std::string expect = p.id + ".platform.json";
        if (f.filename().string() != expect) {
            why = f.string() + ": a profile with id '" + p.id + "' must be named " + expect;
            return false;
        }
        out[p.id] = std::move(p);
    }
    return true;
}

// ── Build settings ──────────────────────────────────────────────────────────
namespace {
// "The Last Rotor" -> "TheLastRotor"; letters and digits only.
std::string identifierOf(const std::string& name) {
    std::string s;
    for (char c : name)
        if (std::isalnum((unsigned char)c)) s += c;
    return s.empty() ? std::string("Game") : s;
}
std::string lower(std::string s) {
    for (char& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}
}  // namespace

bool buildSettingsFromProject(const nlohmann::json& pj, BuildSettings& out, std::string& why) {
    out = {};
    const std::string projectName = pj.is_object() ? pj.value("name", std::string("Game")) : "Game";
    nlohmann::json b = nlohmann::json::object();
    if (pj.is_object())
        if (auto it = pj.find("build"); it != pj.end()) {
            if (!it->is_object()) { why = "project.json \"build\" is not an object"; return false; }
            b = *it;
        }
    auto field = [&](const char* k, std::string& v, const std::string& dflt) {
        if (!str(b, k, v, why, false)) { why = "project.json build." + why; return false; }
        if (v.empty()) v = dflt;
        return true;
    };
    const std::string ident = identifierOf(projectName);
    if (!field("name", out.name, projectName) || !field("executable", out.executable, ident) ||
        !field("appId", out.appId, "com.example." + lower(ident)) || !field("version", out.version, "0.1.0") ||
        !field("company", out.company, "") || !field("icon", out.icon, ""))
        return false;

    static const std::regex appId(R"(^[A-Za-z][A-Za-z0-9-]*(\.[A-Za-z0-9-]+)+$)");
    if (!std::regex_match(out.appId, appId)) {
        why = "project.json build.appId '" + out.appId + "' is not a reverse-DNS id (com.studio.game)";
        return false;
    }
    // Apple's CFBundleShortVersionString and every store: up to three numbers.
    static const std::regex version(R"(^\d{1,5}(\.\d{1,5}){0,2}$)");
    if (!std::regex_match(out.version, version)) {
        why = "project.json build.version '" + out.version + "' is not up to three numbers (1.2.0)";
        return false;
    }
    static const std::regex exe(R"(^[A-Za-z0-9][A-Za-z0-9_-]{0,63}$)");
    if (!std::regex_match(out.executable, exe)) {
        why = "project.json build.executable '" + out.executable + "' must be letters, digits, '-' and '_'";
        return false;
    }

    if (auto pl = b.find("platforms"); pl != b.end()) {
        if (!pl->is_object()) { why = "project.json build.platforms is not an object"; return false; }
        for (auto it = pl->begin(); it != pl->end(); ++it) {
            PlatformSettings ps;
            if (!it->is_object() || !str(*it, "minOs", ps.minOs, why, false) ||
                !str(*it, "channel", ps.channel, why, false) || !strings(*it, "archs", ps.archs, why, false)) {
                why = "project.json build.platforms." + it.key() + ": " + (why.empty() ? "not an object" : why);
                return false;
            }
            out.platforms[it.key()] = std::move(ps);
        }
    }
    return true;
}

bool resolveTarget(const Profile& p, const BuildSettings& s, Target& out, std::string& why) {
    out = {};
    out.profile = &p;
    out.platform = p.id;
    if (p.status != "target") {
        why = "the " + p.id + " target is not built yet (its profile's status is " + p.status + ")";
        return false;
    }
    PlatformSettings ps;
    if (auto it = s.platforms.find(p.id); it != s.platforms.end()) ps = it->second;

    const std::string mo = ps.minOs.empty() ? p.minOsDefault : ps.minOs;
    OsVersion want, floor;
    int cmp = 0;
    parseOsVersion(p.minOsFloor, floor);
    if (!parseOsVersion(mo, want) || !compareOsVersion(want, floor, cmp)) {
        why = "build.platforms." + p.id + ".minOs '" + mo + "' is not a " + p.id + " version like '" + p.minOsDefault + "'";
        return false;
    }
    if (cmp < 0) {
        why = "build.platforms." + p.id + ".minOs " + mo + " is below " + p.id + "'s floor " + p.minOsFloor +
              " (" + p.minOsWhy + ")";
        return false;
    }
    out.minOs = want;

    out.archs = ps.archs.empty() ? p.archsDefault : ps.archs;
    for (const std::string& a : out.archs)
        if (std::find(p.archsSupported.begin(), p.archsSupported.end(), a) == p.archsSupported.end()) {
            std::string known;
            for (const std::string& k : p.archsSupported) known += (known.empty() ? "" : ", ") + k;
            why = "build.platforms." + p.id + ".archs: " + p.id + " does not support '" + a + "' (" + known + ")";
            return false;
        }

    out.channel = ps.channel.empty() ? p.defaultChannel : ps.channel;
    const auto ch = p.channels.find(out.channel);
    if (ch == p.channels.end()) {
        std::string known;
        for (const auto& [n, c] : p.channels) known += (known.empty() ? "" : ", ") + n;
        why = "build.platforms." + p.id + ".channel '" + out.channel + "' is not a " + p.id + " channel (" + known + ")";
        return false;
    }
    if (ch->second.status == "not-built") {
        why = "the " + p.id + " channel '" + out.channel + "' is not built yet";
        return false;
    }
    out.packageSteps = ch->second.package.empty() ? std::vector<std::string>{p.packageDefault}
                                                  : std::vector<std::string>{ch->second.package};
    return true;
}

}  // namespace pkg
