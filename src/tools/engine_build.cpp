// ── engine_build — build a project into a game a player can install ─────────
//
//   engine_build <project-dir> [--dist <dir>] [--platform <p>] [--channel <c>]
//   engine_build <project-dir> --explain-providers [--platform <p>] [--flavour <f>] [--json]
//
// The stages of docs/architecture/build-pipeline.md §2, in order, each one a
// STAGE record in the result file:
//
//   preflight  the provider choice for the target (WO-086), the platform's
//              profile (src/tools/packaging/platforms/<p>.platform.json), the
//              project's "build" settings, every tool and secret the target
//              and its channel need. Every problem is listed at once, before
//              anything is cooked.
//   cook       engine_cook: every asset and scene to cooked binaries.
//   compile    the shipping tree for this target (build-ship/<platform>-<minOs>-
//              <archs>): Release, no source importers, exactly the chosen
//              providers, the min OS and the archs. Then each kit against it,
//              with the same min OS and archs.
//   pack       the cooked closure into packs (.epak, core/content/pack_format.h):
//              one shared pack and one per level. A pack whose inputs did not
//              change is kept.
//   stage      the platform's layout (an .app, or a folder): the player renamed
//              to the game, kits, project.json, the packs, Info.plist.
//   sign       codesign or signtool, as the profile says; ad-hoc or unsigned
//              when no identity is set. Notarized when the secrets are there.
//   package    dmg, zip or tar.gz.
//   verify     reads the package back: signature, min OS of every binary, the
//              highest glibc symbol, the game run from another folder, the
//              bundle unchanged after the run, every pack entry's hash.
//
// Policy is the profile's; how a step is done is this file's. Output goes to
// <dist>/<platform>/: the layout and the package. The result records where:
// DIST, APP, PLAYER, CONTENT, PACKAGE.
//
// ── Add-on protocol: why this tool speaks it ─────────────────────────────────
// Every warning here is a defect in the SHIPPED GAME: a scene whose objects are
// missing, a mesh with no texture, no "standard" shader. They used to go to
// stderr on a run that exited 0, where only a human reading scrollback could see
// them. So each is a WARNING record in a framed result file, with a WARNINGS
// count. The tool reports and the caller decides: --strict makes warnings fatal
// (CI passes it). Exit codes follow the protocol: 1 is "unknown, treat as a
// crash", never a verdict. The editor's Build window (WO-131) runs this tool as
// a child process and reads the same file.
#include "cli_args.h"
#include "stdout_live.h"
#include "tools/packaging/binary_inspect.h"
#include "tools/packaging/build_layout.h"
#include "tools/packaging/pack_writer.h"
#include "tools/packaging/package_closure.h"
#include "tools/packaging/platform_profile.h"

#include <engine/addon_protocol.h>

#include <assetlib/asset_registry.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/content/content_mount.h"
#include "core/content/pack_reader.h"
#include "core/os/os_system.h"
#include "project/provider_resolve.h"


namespace fs = std::filesystem;

#ifndef ENGINE_SOURCE_ROOT
#error "ENGINE_SOURCE_ROOT must be defined by the build"
#endif

// A long tool run, streamed to this process's output: no shell, so a path is
// one argument whatever it holds (quotes, $(...), backticks), never a command.
// The child stays in this process's group, so a terminal's Ctrl-C ends it too.
// Its exit code; -1 when it could not start or was killed.
struct Cmd {
    fs::path exe;
    std::vector<std::string> args;
    Cmd& operator<<(const char* a) { args.push_back(a); return *this; }
    Cmd& operator<<(const std::string& a) { args.push_back(a); return *this; }
    Cmd& operator<<(const fs::path& a) { args.push_back(a.string()); return *this; }
    Cmd& operator<<(const std::vector<std::string>& more) { args.insert(args.end(), more.begin(), more.end()); return *this; }
};
static int run(const Cmd& cmd) {
    std::string line = cmd.exe.string();
    for (const auto& a : cmd.args) line += " " + (a.find_first_of(" \"'$`") != std::string::npos ? "'" + a + "'" : a);
    std::printf("[engine_build] $ %s\n", line.c_str());
    std::fflush(stdout);
    engine::os::SpawnOptions opt;
    opt.ownGroup = false;
    engine::os::Child child;
    std::string why;
    if (!engine::os::spawnProcess(cmd.exe, cmd.args, opt, child, why)) {
        std::printf("[engine_build] could not start %s: %s\n", cmd.exe.string().c_str(), why.c_str());
        return -1;
    }
    const engine::os::ProcessResult pr = engine::os::waitProcess(child);
    return pr.exited ? pr.exitCode : -1;
}

// ── The report ──────────────────────────────────────────────────────────────
namespace addon = engine::addon;

static addon::Result g_report;
static std::string   g_resultPath;      // empty: no caller asked for a result
static int           g_warnings = 0;
static bool          g_strict   = false;

// A warning: printed for a human AND recorded for a caller.
static void warn(const std::string& msg) {
    std::fprintf(stderr, "[engine_build] WARNING: %s\n", msg.c_str());
    g_report.record("WARNING", msg);
    ++g_warnings;
}
static void say(const std::string& msg) { std::printf("[engine_build] %s\n", msg.c_str()); }

// One record per stage: "<stage> ok", "<stage> skipped: <why>", with detail.
static void stageDone(const std::string& stage, const std::string& detail = {}) {
    const std::string line = detail.empty() ? stage + " ok" : stage + " " + detail;
    g_report.record("STAGE", line);
    say("── " + line);
}
static void stageBegin(const std::string& stage) {
    std::printf("\n[engine_build] ══ %s ══\n", stage.c_str());
    std::fflush(stdout);
}

// A path the caller is expected to OPEN, so it must survive exactly or not at
// all: `recordExact` refuses control characters rather than replacing them.
[[nodiscard]] static bool recordPath(const char* key, const fs::path& p) {
    if (g_report.recordExact(key, p.string())) return true;
    std::fprintf(stderr, "[engine_build] path cannot be reported: %s\n", p.string().c_str());
    return false;
}

// Every exit after argument parsing goes through here, so a run that RAN always
// leaves a readable result and a run that did not never leaves a stale one.
static int finish(addon::Verdict v, const std::string& err = {}) {
    std::string error = err;
    if (g_strict && g_warnings > 0 && v == addon::Verdict::Ok) {
        v     = addon::Verdict::Fail;
        error = std::to_string(g_warnings) +
                " warning(s) and --strict was given; each one is a defect in the shipped package";
    }
    g_report.verdict(v);
    if (!error.empty()) g_report.error(error);
    g_report.record("WARNINGS", std::to_string(g_warnings));

    if (!g_resultPath.empty()) {
        std::string werr;
        if (!g_report.writeTo(g_resultPath, werr)) {
            std::fprintf(stderr, "engine_build: %s\n", werr.c_str());
            return addon::exitCode(addon::Exit::Failed);
        }
    }
    if (v == addon::Verdict::Fail) {
        if (error.empty()) std::fprintf(stderr, "engine_build: FAILED\n");
        else               std::fprintf(stderr, "engine_build: FAILED — %s\n", error.c_str());
        return addon::exitCode(addon::Exit::RanWithFailure);
    }
    return addon::exitCode(addon::Exit::Ran);
}
static int failed(const std::string& why) { return finish(addon::Verdict::Fail, why); }

// ── Bounded build parallelism ────────────────────────────────────────────────
// A bare `-j` is unlimited jobs: a fresh ship tree compiles the whole engine at
// once and froze a 24 GB machine. Bounded by cores (leave the OS and the
// editor two) and by RAM (~2 GB per heavy TU, 60% of RAM usable), the same
// policy as the cooker (asset-cook-architecture.md §4.3). ENGINE_BUILD_JOBS
// overrides for a build farm.
static std::vector<std::string> jobFlag() {
    unsigned byCores = std::thread::hardware_concurrency();
    if (byCores == 0) byCores = 2;
    byCores = (byCores > 2) ? byCores - 2 : 1;
    unsigned byMem = byCores;
    if (const uint64_t ramBytes = engine::os::physicalMemoryBytes()) {
        const uint64_t usable = ramBytes * 3 / 5;
        const uint64_t perJob = 2ull * 1024 * 1024 * 1024;
        byMem = (unsigned)std::max<uint64_t>(1, usable / perJob);
    }
    unsigned n = std::min(byCores, byMem);
    if (const char* env = std::getenv("ENGINE_BUILD_JOBS")) {
        const long v = std::strtol(env, nullptr, 10);
        if (v > 0) n = (unsigned)v;
    }
    return {"-j", std::to_string(n)};
}

// Runtime-consumed loose formats: everything else in assets/ is authoring input
// the cook already digested (the shipping player has no importers).
static bool isRuntimeAsset(const fs::path& p) {
    static const std::set<std::string> kExt = {
        ".wav", ".mp3", ".ogg", ".flac",   // audio streams from source
        ".lua",                            // scripts
        ".cube",                           // colour-grading LUTs (lut_library)
    };
    std::string e = p.extension().string();
    for (auto& c : e) c = (char)std::tolower((unsigned char)c);
    return kExt.count(e) > 0;
}

static bool copyFile(const fs::path& from, const fs::path& to) {
    std::error_code ec;
    fs::create_directories(to.parent_path(), ec);
    fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec);
    if (ec) {
        std::fprintf(stderr, "[engine_build] copy failed: %s (%s)\n", from.string().c_str(), ec.message().c_str());
        return false;
    }
    return true;
}

static bool writeText(const fs::path& to, const std::string& text) {
    std::error_code ec;
    fs::create_directories(to.parent_path(), ec);
    std::ofstream f(to, std::ios::binary | std::ios::trunc);
    f << text;
    return (bool)f;
}

static std::string readText(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

static std::vector<uint8_t> readBytes(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

static std::string hex64(uint64_t v) {
    char b[17];
    std::snprintf(b, sizeof b, "%016llx", (unsigned long long)v);
    return b;
}

static uintmax_t treeBytes(const fs::path& dir) {
    uintmax_t total = 0;
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(dir, ec); !ec && it != fs::recursive_directory_iterator();
         it.increment(ec))
        if (it->is_regular_file(ec)) total += it->file_size(ec);
    return total;
}

// What this tool claims about itself, for a host that has not been taught this
// binary. addon_protocol_test cross-checks the RECORD lines against a real run.
static void emitManifest() {
    addon::Result m;
    m.verdict(addon::Verdict::Ok);
    m.record("ID",       "engine_build");
    m.record("TOOL",     "1");
    for (const char* r : {"WARNING", "WARNINGS", "STAGE", "DIST", "APP", "PLAYER", "CONTENT", "PACKAGE", "BYTES"})
        m.record("RECORD", r);
    m.record("CONSUMES", "engine-project");
    m.record("PRODUCES", "shippable-dist");
    addon::writeManifest(m);
}

// ── Providers (WO-086) ──────────────────────────────────────────────────────
static const char* hostPlatform() {
#if defined(__APPLE__)
    return "macos";
#elif defined(_WIN32)
    return "windows";
#elif defined(__ANDROID__)
    return "android";
#elif defined(__linux__)
    return "linux";
#else
#error "engine_build: no platform name for this OS (cmake/platforms/)"
#endif
}

static bool loadProviderInputs(const fs::path& engineRoot, provsel::Inputs& in, std::string& why) {
    std::error_code ec;
    for (fs::recursive_directory_iterator it(engineRoot / "src", ec), end; it != end; it.increment(ec)) {
        if (ec) break;
        const std::string n = it->path().filename().string();
        if (n.size() < 14 || n.compare(n.size() - 14, 14, ".provider.json") != 0) continue;
        try {
            std::ifstream f(it->path());
            provsel::Decl d;
            if (!provsel::declFromManifest(nlohmann::json::parse(f), d, why)) {
                why = it->path().string() + ": " + why;
                return false;
            }
            in.decls.push_back(std::move(d));
        } catch (const std::exception& e) {
            why = it->path().string() + ": " + e.what();
            return false;
        }
    }
    for (const auto& e : fs::directory_iterator(engineRoot / "cmake" / "platforms", ec)) {
        if (e.path().extension() != ".json") continue;
        try {
            std::ifstream f(e.path());
            provsel::Platform p;
            if (!provsel::platformFromTable(nlohmann::json::parse(f), p, why)) {
                why = e.path().string() + ": " + why;
                return false;
            }
            in.platforms[p.name] = std::move(p);
        } catch (const std::exception& ex) {
            why = e.path().string() + ": " + ex.what();
            return false;
        }
    }
    if (in.decls.empty() || in.platforms.empty()) {
        why = "no provider manifests or platform tables under " + engineRoot.string();
        return false;
    }
    return true;
}

static fs::path findTool(const std::string& name);
static fs::path exeName(const std::string& stem) {
#if defined(_WIN32)
    return stem + ".exe";
#else
    return stem;
#endif
}

// git's HEAD, run with no shell (its output through a file beside the work).
static std::string engineRevision(const fs::path& engineRoot, const fs::path& work) {
    const fs::path git = findTool("git");
    if (git.empty()) return "unknown";
    std::error_code ec;
    fs::create_directories(work / "logs", ec);
    const fs::path log = work / "logs" / "git-rev-parse.log";
    const engine::os::ProcessResult pr =
        engine::os::runProcess(git, {"-C", engineRoot.string(), "rev-parse", "HEAD"}, log);
    std::string out = pr.exited && pr.exitCode == 0 ? readText(log) : std::string();
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
    const bool hex = out.size() == 40 && out.find_first_not_of("0123456789abcdef") == std::string::npos;
    return hex ? out : "unknown";
}

// ── Tools on this machine ────────────────────────────────────────────────────
static fs::path findTool(const std::string& name) {
    const char* path = std::getenv("PATH");
    if (!path) return {};
#if defined(_WIN32)
    const char sep = ';';
    const std::vector<std::string> exts = {".exe", ".bat", ".cmd", ""};
#else
    const char sep = ':';
    const std::vector<std::string> exts = {""};
#endif
    std::stringstream ss(path);
    std::string dir;
    std::error_code ec;
    while (std::getline(ss, dir, sep)) {
        if (dir.empty()) continue;
        for (const std::string& e : exts) {
            const fs::path p = fs::path(dir) / (name + e);
            if (fs::is_regular_file(p, ec)) return p;
        }
    }
    return {};
}

// "secret:macos.identity" -> the environment variable that holds it,
// ENGINE_SECRET_MACOS_IDENTITY. Secrets never live in a profile or project.
static std::string secretEnvName(const std::string& ref) {
    std::string n = ref.rfind("secret:", 0) == 0 ? ref.substr(7) : ref;
    for (char& c : n) c = (c == '.' || c == '-') ? '_' : (char)std::toupper((unsigned char)c);
    return "ENGINE_SECRET_" + n;
}
static std::string secret(const std::string& ref) {
    const char* v = std::getenv(secretEnvName(ref).c_str());
    return v ? v : "";
}

// ── The build's state ────────────────────────────────────────────────────────
struct Kit {
    size_t index = 0;          // into proj["kits"]
    std::string name;
    fs::path built;            // the Release library in the ship tree
};

struct Ctx {
    fs::path project, engineRoot, selfDir, dist, outDir, work;
    std::string platform, flavour;
    bool conformance = false, noRun = false;

    provsel::Inputs pin;
    provsel::Result providers;
    std::string selected;          // ENGINE_PROVIDERS_SELECTED
    std::string renderer;          // the chosen renderer provider

    std::map<std::string, pkg::Profile> profiles;
    const pkg::Profile* profile = nullptr;
    pkg::BuildSettings settings;
    pkg::Target target;
    pkg::Layout layout;
    nlohmann::json proj;

    fs::path tool_cmake, tool_codesign, tool_ditto, tool_hdiutil, tool_xcrun, tool_sips, tool_iconutil,
        tool_signtool, tool_docker;
    std::string identity;          // signing identity; empty: ad-hoc / unsigned
    std::string notaryProfile;     // notarytool keychain profile; empty: not notarized
    bool notarize = false;
    std::string container;         // linux: image@digest the shipping tree builds in

    fs::path shipTree, player;
    std::vector<Kit> kits;
    std::vector<fs::path> packs;   // in work/packs
    std::vector<fs::path> packages;
    nlohmann::json state;          // work/state.json
};

static bool isApple(const Ctx& c) { return c.profile->layoutStep == "apple-bundle"; }

// A short tool run whose output is kept in work/logs and echoed: codesign,
// hdiutil, notarytool, the verify run. Long builds use run(), which streams.
struct ToolRun {
    bool started = false, ok = false, timedOut = false;
    int code = -1;
    std::string out;
};
static ToolRun runTool(const Ctx& c, const fs::path& exe, const std::vector<std::string>& args,
                       const fs::path& cwd = {}, int timeoutSec = 0, bool echo = true) {
    std::string line = exe.string();
    for (const auto& a : args) line += " " + (a.find(' ') != std::string::npos ? "\"" + a + "\"" : a);
    say("$ " + line);
    std::error_code ec;
    fs::create_directories(c.work / "logs", ec);
    const fs::path log = c.work / "logs" / (exe.stem().string() + ".log");
    engine::os::Child child;
    engine::os::SpawnOptions opt;
    opt.cwd = cwd;
    opt.outputLog = log;
    ToolRun r;
    std::string why;
    if (!engine::os::spawnProcess(exe, args, opt, child, why)) {
        r.out = "could not start " + exe.string() + ": " + why;
        say(r.out);
        return r;
    }
    r.started = true;
    engine::os::ProcessResult pr;
    if (timeoutSec > 0) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(timeoutSec);
        bool done = false;
        while (!(done = engine::os::pollProcess(child, pr)) && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        if (!done) {
            r.timedOut = true;
            engine::os::stopProcessTree(child, true);
            pr = engine::os::waitProcess(child);
        }
    } else {
        pr = engine::os::waitProcess(child);
    }
    r.out = readText(log);
    r.code = pr.exited ? pr.exitCode : -1;
    r.ok = !r.timedOut && pr.exited && pr.exitCode == 0;
    if (echo && !r.out.empty()) {
        std::printf("%s", r.out.c_str());
        if (r.out.back() != '\n') std::printf("\n");
    }
    std::fflush(stdout);
    return r;
}

// ── preflight ────────────────────────────────────────────────────────────────
// Everything that can be known before work starts, all of it at once: a build
// that fails at `package` after a half-hour compile over a missing tool is the
// thing this stage exists to prevent.
static bool preflight(Ctx& c, std::string& why) {
    std::vector<std::string> problems;
    auto problem = [&](const std::string& p) { problems.push_back(p); };

    std::string err;
    if (!pkg::loadProfiles(c.engineRoot / "src" / "tools" / "packaging" / "platforms", c.profiles, err)) {
        why = "the platform profiles are broken: " + err;
        return false;
    }
    const auto pit = c.profiles.find(c.platform);
    if (pit == c.profiles.end()) {
        why = "there is no platform profile for " + c.platform + " (src/tools/packaging/platforms/)";
        return false;
    }
    c.profile = &pit->second;
    if (!pkg::buildSettingsFromProject(c.proj, c.settings, err)) {
        why = err;
        return false;
    }
    if (!pkg::resolveTarget(*c.profile, c.settings, c.target, err)) {
        why = err;
        return false;
    }
    if (!pkg::layoutFor(c.target, c.settings, c.outDir, c.layout, err)) {
        why = err;
        return false;
    }
    const pkg::Channel& ch = c.profile->channels.at(c.target.channel);
    say("target: " + c.platform + " " + c.target.minOs.text() + " (" +
        [&] { std::string a; for (const auto& x : c.target.archs) a += (a.empty() ? "" : "+") + x; return a; }() +
        "), channel " + c.target.channel + ", " + c.settings.name + " " + c.settings.version + " (" +
        c.settings.appId + ")");

    // Tools.
    auto need = [&](fs::path& slot, const char* name, const std::string& forWhat) {
        slot = findTool(name);
        if (slot.empty()) problem(std::string("the tool '") + name + "' is not on PATH; it is needed to " + forWhat);
    };
    need(c.tool_cmake, "cmake", "compile the shipping tree");
    const auto& steps = c.target.packageSteps;
    const bool wantsDmg = std::find(steps.begin(), steps.end(), "dmg") != steps.end();
    if (c.profile->signStep == "codesign") need(c.tool_codesign, "codesign", "sign the app");
    if (isApple(c)) need(c.tool_ditto, "ditto", "copy and zip the app with its signature intact");
    if (wantsDmg) need(c.tool_hdiutil, "hdiutil", "make the dmg");
    if (!c.settings.icon.empty()) {
        const fs::path icon = c.project / c.settings.icon;
        std::error_code ec;
        if (!fs::is_regular_file(icon, ec))
            problem("project.json build.icon names " + icon.string() + ", which is not a file");
        if (isApple(c)) {
            need(c.tool_sips, "sips", "scale the icon");
            need(c.tool_iconutil, "iconutil", "make the icon's .icns");
        }
    }

    // Identity. A missing one is ad-hoc (macOS) or unsigned (Windows): fine on
    // this machine, a warning for a channel that ships to other people.
    if (!c.profile->signIdentity.empty()) c.identity = secret(c.profile->signIdentity);
    if (c.profile->signStep == "signtool" && !c.identity.empty())
        need(c.tool_signtool, "signtool", "sign the game (" + secretEnvName(c.profile->signIdentity) + " is set)");
    if (c.profile->signStep == "codesign") {
        c.notaryProfile = secret("secret:macos.notary-profile");
        const bool developerId = c.identity.find("Developer ID Application") != std::string::npos;
        c.notarize = developerId && !c.notaryProfile.empty();
        if (c.notarize) need(c.tool_xcrun, "xcrun", "notarize (notarytool) and staple (stapler)");
    }

    // The channel's requirements, by name. One engine_build does not know is
    // refused, never skipped.
    for (const std::string& n : ch.needs) {
        if (n == "notarize") {
            if (!c.notarize)
                problem("the " + c.target.channel + " channel needs notarization: set " +
                        secretEnvName(c.profile->signIdentity) + " to a \"Developer ID Application: …\" identity "
                        "and " + secretEnvName("secret:macos.notary-profile") +
                        " to a notarytool keychain profile (xcrun notarytool store-credentials)");
        } else if (n == "signed") {
            if (c.identity.empty())
                problem("the " + c.target.channel + " channel needs a signed game: set " +
                        secretEnvName(c.profile->signIdentity) + " to the certificate's SHA-1 thumbprint");
        } else if (n == "built-in-sniper-sdk") {
            need(c.tool_docker, "docker", "build inside the Steam Linux Runtime SDK");
            const pkg::Rule* r = c.profile->rule("linux.steam-sniper");
            const std::string image = r && r->value.is_object() ? r->value.value("image", "") : "";
            const std::string digest = r && r->value.is_object() ? r->value.value("digest", "") : "";
            if (image.empty() || digest.empty())
                problem("the steam channel builds in the sniper SDK image pinned by digest: set the "
                        "linux.steam-sniper rule's value.digest in linux.platform.json (docker pull " +
                        (image.empty() ? std::string("<image>") : image) + ", then docker inspect)");
            else
                c.container = image + "@" + digest;
        } else {
            problem("the " + c.target.channel + " channel needs '" + n + "', which engine_build does not do yet");
        }
    }

    static const std::set<std::string> kVerify = {
        "codesign-strict", "minos-matches", "runs-from-root-cwd", "runs-from-other-cwd",
        "bundle-unchanged-after-run", "packs-intact", "authenticode", "max-glibc", "rpath-origin"};
    for (const std::string& v : c.profile->verify)
        if (!kVerify.count(v)) problem("the " + c.platform + " profile verifies '" + v + "', which engine_build does not do yet");
    static const std::set<std::string> kPackage = {"dmg", "zip", "tar.gz"};
    for (const std::string& p : steps)
        if (!kPackage.count(p)) problem("the package step '" + p + "' is not built yet");

    if (!problems.empty()) {
        why = std::to_string(problems.size()) + " problem(s) before the build could start:";
        for (const auto& p : problems) why += "\n  - " + p;
        return false;
    }
    if (c.identity.empty() && c.profile->signStep != "none") {
        const std::string what = c.profile->signStep == "codesign" ? "signed ad-hoc: it runs on this Mac only"
                                                                   : "unsigned";
        if (c.target.channel == "local") say("no signing identity (" + secretEnvName(c.profile->signIdentity) + "): " + what);
        else warn("no signing identity (" + secretEnvName(c.profile->signIdentity) + "): the game is " + what);
    }
    if (c.profile->signStep == "codesign" && !c.notarize && c.target.channel != "local")
        warn("not notarized: Gatekeeper will block the game on other Macs");
    return true;
}

// ── compile ──────────────────────────────────────────────────────────────────
// The min OS and archs as configure flags for this platform (build-pipeline.md
// §3): one setting, carried to every compiler call of the tree and the kits.
static std::vector<std::string> targetFlags(const Ctx& c) {
    std::vector<std::string> f;
    if (c.platform == "macos") {
        std::string archs;
        for (const auto& a : c.target.archs) archs += (archs.empty() ? "" : ";") + a;
        f.push_back("-DCMAKE_OSX_DEPLOYMENT_TARGET=" + c.target.minOs.text());
        f.push_back("-DCMAKE_OSX_ARCHITECTURES=" + archs);
    } else if (c.platform == "windows") {
        // _WIN32_WINNT names a Windows generation, not a build: every 10.x and
        // 11 is 0x0A00. The build number is the floor the profile checks.
        f.push_back("-DENGINE_WIN32_WINNT=0x0A00");
    } else if (c.platform == "linux") {
        f.push_back("-DCMAKE_INSTALL_RPATH=$ORIGIN/lib");   // one argument: no shell expands it
        f.push_back("-DCMAKE_BUILD_WITH_INSTALL_RPATH=ON");
    }
    return f;
}

// A cmake command, inside the build container when the target has one.
static Cmd cmakeCmd(const Ctx& c) {
    if (c.container.empty()) return Cmd{c.tool_cmake, {}};
    // The engine and the project at the same paths inside, so the tree's
    // absolute paths stay valid; run as this user, so the files stay theirs.
    Cmd d{c.tool_docker, {"run", "--rm"}};
    uint32_t uid = 0, gid = 0;
    if (engine::os::userAndGroupIds(uid, gid)) d << "-u" << (std::to_string(uid) + ":" + std::to_string(gid));
    d << "-v" << (c.engineRoot.string() + ":" + c.engineRoot.string()) << "-v"
      << (c.project.string() + ":" + c.project.string()) << "-w" << c.engineRoot << c.container << "cmake";
    return d;
}

static std::string shipKey(const Ctx& c) {
    std::string k = c.platform + "-" + c.target.minOs.text();
    for (size_t i = 0; i < c.target.archs.size(); ++i) k += (i ? "+" : "-") + c.target.archs[i];
    return k;
}

static bool compile(Ctx& c, std::string& why) {
    c.shipTree = c.engineRoot / "build-ship" / shipKey(c);
    // Kits built by the engine's own tree name their target there ("target":
    // "last_rotor_kit"): a sample whose CMake is part of the engine's. They
    // build in the shipping tree, beside the player, with its min OS and archs.
    if (!c.proj.contains("kits")) c.proj["kits"] = nlohmann::json::array();
    std::vector<std::string> treeKits;
    std::string treeKitsText;
    for (const auto& kit : c.proj["kits"])
        if (kit.value("enabled", true) && kit.contains("target")) {
            const std::string t = kit.value("target", std::string{});
            if (t.empty() || t.find_first_of(" \"';&|$`") != std::string::npos) {
                why = "kit '" + kit.value("name", std::string("?")) + "': \"target\" is not a target name";
                return false;
            }
            treeKits.push_back(t);
            treeKitsText += " " + t;
        }
    std::vector<std::string> generator;
#ifdef ENGINE_CMAKE_GENERATOR
    if (!fs::exists(c.shipTree / "CMakeCache.txt") && std::string(ENGINE_CMAKE_GENERATOR).size())
        generator = {"-G", ENGINE_CMAKE_GENERATOR};
#endif
    const std::vector<std::string> flags = targetFlags(c);
    if (run(cmakeCmd(c) << "-S" << c.engineRoot << "-B" << c.shipTree << generator
                        << "-DENGINE_WITH_SOURCE_IMPORTERS=OFF" << "-DCMAKE_BUILD_TYPE=Release"
                        // The player is all a game ships: no editor, tools, samples or tests.
                        << "-DENGINE_BUILD_EDITOR=OFF" << "-DENGINE_BUILD_TOOLS=OFF" << "-DBUILD_TESTING=OFF"
                        << (treeKits.empty() ? "-DENGINE_BUILD_SAMPLES=OFF" : "-DENGINE_BUILD_SAMPLES=ON")
                        << ("-DENGINE_PROVIDERS_SELECTED=" + c.selected) << flags
                        // Stated every time, ON or OFF: the tree is reused, and a cached ON
                        // from a test package must never reach a game's player.
                        << (c.conformance ? "-DENGINE_PLAYER_CONFORMANCE=ON" : "-DENGINE_PLAYER_CONFORMANCE=OFF")) != 0) {
        why = "configuring the shipping tree failed";
        return false;
    }
    // What the tree could build, now that CMake has looked: every chosen
    // provider must be in it, refused before the player compiles.
    try {
        std::ifstream f(c.shipTree / "providers.json");
        const nlohmann::json built = nlohmann::json::parse(f);
        for (const provsel::KindResult& k : c.providers.kinds) {
            bool ok = false;
            std::string whyNot = "it is not declared in the shipping tree";
            for (const auto& p : built.at("providers"))
                if (p.value("kind", "") == k.kind && p.value("name", "") == k.chosen) {
                    ok = p.value("built", 0) == 1;
                    whyNot = p.value("why_not", "");
                }
            if (!ok) {
                why = "the " + k.kind + " provider '" + k.chosen + "' cannot be built for this game: " + whyNot;
                return false;
            }
        }
    } catch (const std::exception& e) {
        why = std::string("reading the shipping tree's providers.json failed: ") + e.what();
        return false;
    }
    if (run(cmakeCmd(c) << "--build" << c.shipTree << "--target" << "engine_player" << treeKits << jobFlag()) != 0) {
        why = treeKits.empty() ? "building engine_player failed" : "building engine_player and" + treeKitsText + " failed";
        return false;
    }
#if defined(_WIN32)
    c.player = c.shipTree / "engine_player.exe";
#else
    c.player = c.shipTree / "engine_player";
#endif

    // Kits and the game module, Release, against the same posture, min OS and
    // archs. Per-config artifacts: a Debug kit references debug-only engine
    // symbols a Release player does not carry, and fails at dlopen.
    for (size_t i = 0; i < c.proj["kits"].size(); ++i) {
        const auto& kit = c.proj["kits"][i];
        if (!kit.value("enabled", true)) continue;
        const std::string name = kit.value("name", "?");
        const fs::path module = kit.value("module", std::string{});
        if (kit.contains("target")) {
            fs::path built;
            for (const fs::path& at : {c.shipTree / "kits" / module.filename(), c.shipTree / module.filename()})
                if (fs::is_regular_file(at)) { built = at; break; }
            if (built.empty()) {
                why = "kit '" + name + "': the target " + kit.value("target", std::string{}) + " built no " +
                      module.filename().string() + " in " + c.shipTree.string();
                return false;
            }
            c.kits.push_back({i, name, built});
            continue;
        }
        // Layout convention: <kit-src>/build/lib<x> — the source is two folders up.
        const fs::path srcDir = fs::weakly_canonical(c.project / module.parent_path().parent_path());
        const fs::path kitBuild = c.shipTree / "kits" / name;
        if (!fs::exists(srcDir / "CMakeLists.txt")) {
            why = "kit '" + name + "': no CMakeLists at " + srcDir.string();
            return false;
        }
        if (run(cmakeCmd(c) << "-S" << srcDir << "-B" << kitBuild << generator << "-DCMAKE_BUILD_TYPE=Release"
                            << ("-DENGINE_ROOT=" + c.engineRoot.string()) << flags) != 0) {
            why = "kit '" + name + "': configure failed";
            return false;
        }
        if (run(cmakeCmd(c) << "--build" << kitBuild << jobFlag()) != 0) {
            why = "kit '" + name + "': build failed";
            return false;
        }
        const fs::path built = kitBuild / module.filename();
        if (!fs::is_regular_file(built)) {
            why = "kit '" + name + "': built module not found at " + built.string();
            return false;
        }
        c.kits.push_back({i, name, built});
    }
    return true;
}

// ── pack ─────────────────────────────────────────────────────────────────────
// The cooked closure, by the key the runtime asks for (root-relative). Only
// what is referenced ships: fps_shooter's un-walked .cache was 3.1 GB.
struct Content {
    std::map<std::string, fs::path> files;                     // key -> source
    std::map<std::string, std::set<std::string>> levels;       // scene stem -> keys it uses
};

static bool gatherContent(Ctx& c, Content& out, std::string& why) {
    const fs::path cache = c.project / ".cache";
    const fs::path staged = c.work / "staged";
    std::error_code ec;
    fs::remove_all(staged, ec);
    auto add = [&](const std::string& key, const fs::path& src) { out.files[key] = src; };

    for (auto& e : fs::directory_iterator(cache / "scenes", ec))
        if (e.path().extension() == ".cooked") add(".cache/scenes/" + e.path().filename().string(), e.path());

    const auto sceneRefs = pkg::sceneMeshRefs(cache / "scenes");
    for (const std::string& bad : sceneRefs.unreadableScenes)
        warn("unreadable cooked scene " + bad + " — every object in it is MISSING from the package");
    if (sceneRefs.scenesRead == 0) warn("no cooked scenes read — the package has no content");

    // Templates (WO-110): every cooked one, as a game may spawn any of them by
    // name, with its meshes, in the shared pack (no level owns a template).
    for (auto& e : fs::directory_iterator(cache / "prefabs", ec))
        if (e.path().extension() == ".cooked") add(".cache/prefabs/" + e.path().filename().string(), e.path());
    const auto prefabRefs = pkg::sceneMeshRefs(cache / "prefabs");
    for (const std::string& bad : prefabRefs.unreadableScenes)
        warn("unreadable cooked template " + bad + " — its meshes are MISSING from the package");
    std::vector<std::string> meshes = sceneRefs.meshes;
    const std::set<std::string> inScenes(meshes.begin(), meshes.end());
    for (const std::string& m : prefabRefs.meshes)
        if (!inScenes.count(m)) meshes.push_back(m);

    // Each mesh's closure once, then each scene's keys from it.
    std::map<std::string, std::vector<std::string>> closureOf;   // "meshs/x.cooked" -> keys
    for (const std::string& rel : meshes) {
        const fs::path cooked = cache / rel;
        if (!fs::exists(cooked)) {
            warn("scene references missing cooked mesh: " + rel);
            continue;
        }
        // What the mesh REFERENCES, never what its filename suggests
        // (package_closure.h records the bug that rule encodes).
        const auto closure = pkg::meshClosure(cooked);
        if (closure.unreadable) {
            warn("cannot read cooked mesh " + rel + " — it and its textures will not ship");
            continue;
        }
        for (const std::string& miss : closure.missing)
            warn("mesh " + rel + " references missing texture " + miss + " — it will render untextured");
        auto& keys = closureOf[rel];
        for (const fs::path& f : closure.files) {
            const std::string key = ".cache/meshs/" + f.filename().string();
            add(key, f);
            keys.push_back(key);
        }
    }
    for (const auto& [sceneFile, meshes] : sceneRefs.byScene) {
        auto& lv = out.levels[fs::path(sceneFile).stem().string()];
        lv.insert(".cache/scenes/" + sceneFile);
        for (const std::string& m : meshes)
            if (auto it = closureOf.find(m); it != closureOf.end()) lv.insert(it->second.begin(), it->second.end());
    }

    // Shaders, by name from .cache/shaders (a shipped game has no registry):
    // all of them, a handful of KB.
    const auto shaders = pkg::shaderFiles(cache / "shaders");
    for (const std::string& bad : shaders.unreadable)
        warn("unreadable cooked shader " + bad + " — the shader it provides will be missing");
    for (const std::string& dup : shaders.duplicateNames)
        warn("two cooked shaders both declare \"" + dup + "\" — one shadows the other (stale cook?)");
    for (const fs::path& f : shaders.files) add(".cache/shaders/" + f.filename().string(), f);
    // Name-level: without "standard" the player falls back to compiled-in
    // shading and renders CORRECTLY, so nothing looks wrong.
    if (!shaders.provides("standard"))
        warn("no cooked shader declares \"standard\" — the player will fall back to compiled-in shaders and "
             "custom shading will not run");

    // Materials, with each texture resolved to its cooked path first: the
    // rewritten .cmat is what ships (a shipped game has no registry.db).
    const auto materials = pkg::materialFiles(cache / "materials");
    for (const std::string& bad : materials.unreadable)
        warn("unreadable cooked material " + bad + " — the look it provides will be missing");
    for (const std::string& dup : materials.duplicateNames)
        warn("two cooked materials both declare \"" + dup + "\" — one shadows the other (stale cook?)");
    assetlib::AssetRegistry reg;
    const bool haveRegistry = reg.open(cache / "registry.db");
    if (haveRegistry) {
        const auto texSet = pkg::resolveMaterialTextures(materials, reg, cache, staged / ".cache" / "materials");
        for (const std::string& rel : texSet.cookedRel) add(".cache/" + rel, cache / rel);
        for (const std::string& bad : texSet.unresolved)
            warn("material texture " + bad + " has no cooked output — it will ship UNTEXTURED");
        for (auto& e : fs::directory_iterator(staged / ".cache" / "materials", ec))
            if (e.is_regular_file()) add(".cache/materials/" + e.path().filename().string(), e.path());
        // Every cooked clip, under the name the registry-free runtime looks for.
        for (const pkg::ClipFile& cl : pkg::packagedClips(reg, cache))
            add(".cache/anim/" + cl.packagedName, cache / cl.cookedRel);
    } else {
        warn("no registry at " + (cache / "registry.db").string() +
             " — material textures cannot be resolved (they ship UNTEXTURED) and no animation clips ship");
    }

    // assets/: runtime-consumed formats only.
    for (auto it = fs::recursive_directory_iterator(c.project / "assets", ec);
         !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
        if (it->is_regular_file() && isRuntimeAsset(it->path()))
            add(fs::relative(it->path(), c.project, ec).generic_string(), it->path());
    if (fs::is_regular_file(c.project / "input.json")) add("input.json", c.project / "input.json");
    if (out.files.empty()) {
        why = "nothing to pack: the project has no cooked content";
        return false;
    }
    return true;
}

static bool pack(Ctx& c, std::string& detail, std::string& why) {
    Content content;
    if (!gatherContent(c, content, why)) return false;
    std::set<std::string> all;
    for (const auto& [k, _] : content.files) all.insert(k);
    const auto plan = pkg::planPacks(content.levels, all);

    const fs::path dir = c.work / "packs";
    std::error_code ec;
    fs::create_directories(dir, ec);
    nlohmann::json prev = c.state.value("packs", nlohmann::json::object());
    nlohmann::json next = nlohmann::json::object();
    size_t written = 0, kept = 0, entries = 0;
    uint64_t raw = 0, stored = 0;
    for (const auto& [name, keys] : plan) {
        // The inputs, by content: a pack is remade only when one changed.
        pkg::Digest d;
        d.add((uint64_t)pkg::kPackLevel);
        std::vector<pkg::PackInput> inputs;
        for (const std::string& k : keys) {
            const fs::path& src = content.files.at(k);
            uint64_t h = 0;
            if (!pkg::fileHash(src, h)) {
                why = "cannot read " + src.string();
                return false;
            }
            d.add(k).add(h);
            inputs.push_back({k, src, pkg::isStreamedKey(k)});
        }
        const std::string inputsKey = d.hex();
        const fs::path out = dir / (name + std::string(content::kPackExt));
        uint64_t have = 0;
        if (prev.contains(name) && prev[name].value("inputs", "") == inputsKey && pkg::fileHash(out, have) &&
            prev[name].value("hash", "") == hex64(have)) {
            ++kept;
            next[name] = prev[name];
        } else {
            pkg::PackStats s;
            if (!pkg::writePack(out, inputs, &s, why)) {
                why = "writing the pack " + name + ": " + why;
                return false;
            }
            pkg::fileHash(out, have);
            raw += s.rawBytes;
            stored += s.storedBytes;
            ++written;
            next[name] = {{"inputs", inputsKey}, {"hash", hex64(have)}};
            say("pack " + name + ": " + std::to_string(s.entries) + " entries, " +
                std::to_string(s.rawBytes / 1024) + " KiB -> " + std::to_string(s.storedBytes / 1024) + " KiB");
        }
        entries += keys.size();
        c.packs.push_back(out);
    }
    // Packs no longer planned (a level removed) are moved aside, not shipped.
    for (auto& e : fs::directory_iterator(dir, ec))
        if (e.path().extension() == content::kPackExt &&
            std::find(c.packs.begin(), c.packs.end(), e.path()) == c.packs.end())
            fs::remove(e.path(), ec);
    c.state["packs"] = next;
    detail = written == 0 ? "skipped: unchanged (" + std::to_string(kept) + " pack(s), " + std::to_string(entries) + " entries)"
                          : "ok: " + std::to_string(plan.size()) + " pack(s), " + std::to_string(entries) +
                                " entries; " + std::to_string(written) + " written (" + std::to_string(raw / 1024) +
                                " KiB -> " + std::to_string(stored / 1024) + " KiB), " + std::to_string(kept) + " kept";
    return true;
}

// ── stage ────────────────────────────────────────────────────────────────────
static bool placeFile(const fs::path& from, const fs::path& to) {
    std::error_code ec;
    fs::create_directories(to.parent_path(), ec);
    fs::remove(to, ec);
    // A hard link when the volume allows: packs are large and never written to
    // after they are made (a signature only hashes them).
    fs::create_hard_link(from, to, ec);
    if (!ec) return true;
    return copyFile(from, to);
}

static bool makeIcon(Ctx& c, const fs::path& icns, std::string& why) {
    const fs::path set = c.work / "AppIcon.iconset";
    std::error_code ec;
    fs::remove_all(set, ec);
    fs::create_directories(set, ec);
    const fs::path src = c.project / c.settings.icon;
    for (int s : {16, 32, 128, 256, 512}) {
        for (int scale : {1, 2}) {
            const int px = s * scale;
            const std::string name = "icon_" + std::to_string(s) + "x" + std::to_string(s) + (scale == 2 ? "@2x" : "") + ".png";
            if (!runTool(c, c.tool_sips, {"-s", "format", "png", "-z", std::to_string(px), std::to_string(px), src.string(),
                                          "--out", (set / name).string()}, {}, 0, false).ok) {
                why = "sips could not scale the icon " + src.string();
                return false;
            }
        }
    }
    if (!runTool(c, c.tool_iconutil, {"-c", "icns", set.string(), "-o", icns.string()}).ok) {
        why = "iconutil could not make " + icns.string();
        return false;
    }
    return true;
}

static nlohmann::json providersLock(const Ctx& c) {
    nlohmann::json lock = {{"platform", c.platform}, {"flavour", c.flavour},
                           {"engine_revision", engineRevision(c.engineRoot, c.work)}};
    nlohmann::json list = nlohmann::json::array();
    for (const provsel::KindResult& k : c.providers.kinds) {
        std::string contract;
        for (const provsel::Decl& d : c.pin.decls)
            if (d.kind == k.kind && d.name == k.chosen) contract = d.contract;
        list.push_back({{"kind", k.kind}, {"name", k.chosen}, {"contract", contract}, {"chosen_by", k.key}});
    }
    lock["providers"] = list;
    lock["conformance"] = c.conformance;   // a test package, never a game's (WO-093)
    lock["rhi"] = {{"order", c.providers.rhiOrder}, {"chosen_by", c.providers.rhiChosenBy}};   // WO-089
    return lock;
}

// Every input of stage, sign and package in one key: when it and the layout on
// disk match the last build, the three are skipped.
static std::string outputsKey(const Ctx& c, const std::string& projectText, const std::string& lockText) {
    pkg::Digest d;
    auto addStr = [&](const std::string& s) { d.add(s); };
    auto addFile = [&](const fs::path& p) {
        uint64_t h = 0;
        pkg::fileHash(p, h);
        d.add(h).add(p.filename().string());
    };
    addFile(c.player);
    for (const Kit& k : c.kits) addFile(k.built);
    for (const fs::path& p : c.packs) addFile(p);
    if (!c.settings.icon.empty()) addFile(c.project / c.settings.icon);
    addStr(projectText);
    addStr(lockText.substr(0, lockText.find("\"engine_revision\"")));   // the revision moves every commit
    addStr(c.identity);
    addStr(c.notarize ? "notarize" : "");
    for (const auto& s : c.target.packageSteps) addStr(s);
    addStr(pkg::infoPlist(c.target, c.settings, c.settings.version, !c.settings.icon.empty()));
    return d.hex();
}

static std::string digestKey(const std::vector<pkg::TreeEntry>& d) {
    pkg::Digest k;
    for (const auto& e : d) k.add(e.path).add(e.size).add(e.hash);
    return k.hex();
}

static bool stageLayout(Ctx& c, const std::string& projectText, const std::string& lockText, std::string& why) {
    const pkg::Layout& L = c.layout;
    std::error_code ec;
    fs::remove_all(L.root, ec);
    if (ec) {
        why = "cannot clear " + L.root.string() + ": " + ec.message();
        return false;
    }
    for (const fs::path& d : {L.executable.parent_path(), L.libraries, L.content}) fs::create_directories(d, ec);
    if (!copyFile(c.player, L.executable)) {
        why = "copying the player failed";
        return false;
    }
    fs::permissions(L.executable, fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec |
                                      fs::perms::others_read | fs::perms::others_exec, ec);
    for (const Kit& k : c.kits)
        if (!copyFile(k.built, L.libraries / k.built.filename())) {
            why = "copying the kit '" + k.name + "' failed";
            return false;
        }
    if (!writeText(L.content / "project.json", projectText) ||
        !writeText(L.content / "providers.lock.json", lockText)) {
        why = "writing project.json in " + L.content.string() + " failed";
        return false;
    }
    for (const fs::path& p : c.packs)
        if (!placeFile(p, L.content / content::kPackDir / p.filename())) {
            why = "placing the pack " + p.filename().string() + " failed";
            return false;
        }
    if (isApple(c)) {
        const bool icon = !c.settings.icon.empty();
        if (icon && !makeIcon(c, L.content / "AppIcon.icns", why)) return false;
        if (!writeText(L.metadata, pkg::infoPlist(c.target, c.settings, c.settings.version, icon)) ||
            !writeText(L.root / "Contents" / "PkgInfo", "APPL????")) {
            why = "writing Info.plist failed";
            return false;
        }
    }
    return true;
}

// ── sign ─────────────────────────────────────────────────────────────────────
static bool notarizeFile(Ctx& c, const fs::path& file, std::string& why) {
    const ToolRun r = runTool(c, c.tool_xcrun, {"notarytool", "submit", file.string(), "--keychain-profile",
                                                c.notaryProfile, "--wait"});
    if (!r.ok || r.out.find("status: Accepted") == std::string::npos) {
        why = "notarization of " + file.filename().string() +
              " was not accepted (xcrun notarytool log <id> --keychain-profile … says why)";
        return false;
    }
    return true;
}

static bool sign(Ctx& c, std::string& detail, std::string& why) {
    const pkg::Layout& L = c.layout;
    if (c.profile->signStep == "codesign") {
        // Inside out (macos.sign-inside-out): nested code first, then the app.
        // A real identity signs with the Hardened Runtime and a secure
        // timestamp (macos.hardened-runtime); ad-hoc signs without either: the
        // runtime's library validation would refuse ad-hoc kits, which have no
        // Team ID to match.
        const bool adhoc = c.identity.empty();
        std::vector<std::string> base = {"--force", "--sign", adhoc ? "-" : c.identity};
        if (adhoc) base.push_back("--timestamp=none");
        else { base.push_back("--options"); base.push_back("runtime"); base.push_back("--timestamp"); }
        std::error_code ec;
        std::vector<fs::path> nested;
        for (auto it = fs::recursive_directory_iterator(L.libraries, ec); !ec && it != fs::recursive_directory_iterator();
             it.increment(ec))
            if (it->is_regular_file() && pkg::isMachO(readBytes(it->path()))) nested.push_back(it->path());
        std::sort(nested.begin(), nested.end());
        nested.push_back(L.root);
        for (const fs::path& p : nested) {
            auto args = base;
            args.push_back(p.string());
            if (!runTool(c, c.tool_codesign, args).ok) {
                why = "codesign failed on " + p.string();
                return false;
            }
        }
        detail = adhoc ? "ok: ad-hoc (this Mac only)" : "ok: " + c.identity;
        if (c.notarize) {
            const fs::path zip = c.work / "notarize.zip";
            fs::remove(zip, ec);
            if (!runTool(c, c.tool_ditto, {"-c", "-k", "--sequesterRsrc", "--keepParent", L.root.string(), zip.string()}).ok) {
                why = "zipping the app for notarization failed";
                return false;
            }
            if (!notarizeFile(c, zip, why)) return false;
            if (!runTool(c, c.tool_xcrun, {"stapler", "staple", L.root.string()}).ok) {
                why = "stapling the notarization ticket to the app failed";
                return false;
            }
            detail += ", notarized and stapled";
        }
        return true;
    }
    if (c.profile->signStep == "signtool") {
        if (c.identity.empty()) {
            detail = "skipped: unsigned (no " + secretEnvName(c.profile->signIdentity) + ")";
            return true;
        }
        const char* ts = std::getenv("ENGINE_SECRET_WINDOWS_TIMESTAMP_URL");
        std::error_code ec;
        std::vector<fs::path> files = {L.executable};
        for (auto& e : fs::directory_iterator(L.libraries, ec))
            if (e.path().extension() == ".dll") files.push_back(e.path());
        for (const fs::path& p : files)
            if (!runTool(c, c.tool_signtool, {"sign", "/fd", "SHA256", "/tr", ts ? ts : "http://timestamp.digicert.com",
                                              "/td", "SHA256", "/sha1", c.identity, p.string()}).ok) {
                why = "signtool failed on " + p.string();
                return false;
            }
        detail = "ok: signed and timestamped";
        return true;
    }
    detail = "skipped: the " + c.platform + " profile does not sign";
    return true;
}

// ── package ──────────────────────────────────────────────────────────────────
static bool package(Ctx& c, std::string& why) {
    const pkg::Layout& L = c.layout;
    std::error_code ec;
    for (const std::string& step : c.target.packageSteps) {
        const std::string ext = step;
        const fs::path out = c.outDir / pkg::packageFileName(c.target, c.settings, ext);
        fs::remove(out, ec);
        if (step == "dmg") {
            // The app beside a link to /Applications: drag to install.
            const fs::path root = c.work / "dmg";
            fs::remove_all(root, ec);
            fs::create_directories(root, ec);
            if (!runTool(c, c.tool_ditto, {L.root.string(), (root / L.root.filename()).string()}).ok) {
                why = "copying the app for the dmg failed";
                return false;
            }
            fs::create_directory_symlink("/Applications", root / "Applications", ec);
            if (!runTool(c, c.tool_hdiutil, {"create", "-volname", c.settings.name, "-srcfolder", root.string(), "-ov",
                                             "-format", "UDZO", out.string()}).ok) {
                why = "hdiutil could not make " + out.string();
                return false;
            }
            fs::remove_all(root, ec);
            if (!c.identity.empty() &&
                !runTool(c, c.tool_codesign, {"--force", "--sign", c.identity, "--timestamp", out.string()}).ok) {
                why = "codesign failed on the dmg";
                return false;
            }
            if (c.notarize) {
                if (!notarizeFile(c, out, why)) return false;
                if (!runTool(c, c.tool_xcrun, {"stapler", "staple", out.string()}).ok) {
                    why = "stapling the notarization ticket to the dmg failed";
                    return false;
                }
            }
        } else if (step == "zip" && isApple(c)) {
            if (!runTool(c, c.tool_ditto, {"-c", "-k", "--sequesterRsrc", "--keepParent", L.root.string(), out.string()}).ok) {
                why = "ditto could not make " + out.string();
                return false;
            }
        } else if (step == "zip" || step == "tar.gz") {
            // cmake -E tar: libarchive, on every host, keeping the executable bit.
            std::vector<std::string> args = {"-E", "tar", step == "zip" ? "cf" : "czf", out.string()};
            if (step == "zip") args.push_back("--format=zip");
            args.push_back(L.root.filename().string());
            if (!runTool(c, c.tool_cmake, args, c.outDir).ok) {
                why = "cmake -E tar could not make " + out.string();
                return false;
            }
        }
        if (!fs::is_regular_file(out)) {
            why = "the package " + out.string() + " was not made";
            return false;
        }
        c.packages.push_back(out);
    }
    return true;
}

// ── verify ───────────────────────────────────────────────────────────────────
static bool haveDisplay() {
#if defined(__APPLE__) || defined(_WIN32)
    return true;
#else
    return std::getenv("DISPLAY") || std::getenv("WAYLAND_DISPLAY");
#endif
}

// The game, started from a folder that is not its own, for 120 frames:
// headless when it has no renderer, in a window when there is a display.
// "" ran; "skip: …" could not run here; anything else is the failure.
static std::string runGame(Ctx& c, const fs::path& cwd) {
    std::vector<std::string> args;
    if (c.renderer == "none") args = {"--headless", "--frames", "120"};
    else if (c.noRun) return "skip: --no-run";
    else if (!haveDisplay()) return "skip: no display, and the game has a renderer";
    else args = {"--frames", "120"};
    const ToolRun r = runTool(c, c.layout.executable, args, cwd, 180);
    if (r.timedOut) return "the game did not finish 120 frames in 180 s";
    if (!r.ok) return "the game exited " + std::to_string(r.code) + " when started from " + cwd.string();
    return "";
}

static bool verify(Ctx& c, std::vector<std::string>& passed, std::string& why) {
    const pkg::Layout& L = c.layout;
    const auto& steps = c.profile->verify;
    auto wants = [&](const char* s) { return std::find(steps.begin(), steps.end(), s) != steps.end(); };
    std::error_code ec;

    if (wants("packs-intact")) {
        size_t n = 0;
        for (auto& e : fs::directory_iterator(L.content / content::kPackDir, ec)) {
            content::PackReader r;
            std::string err;
            if (!r.open(e.path(), err)) {
                why = "the shipped pack " + e.path().filename().string() + " does not open: " + err;
                return false;
            }
            std::vector<uint8_t> buf;
            for (size_t i = 0; i < r.size(); ++i) {
                if (!r.read(i, buf, err)) {
                    why = "the shipped pack " + e.path().filename().string() + " entry " + std::string(r.path(i)) + ": " + err;
                    return false;
                }
                ++n;
            }
        }
        passed.push_back("packs-intact (" + std::to_string(n) + " entries)");
    }

    if (wants("codesign-strict")) {
        if (!runTool(c, c.tool_codesign, {"--verify", "--deep", "--strict", "--verbose=2", L.root.string()}).ok) {
            why = "codesign --verify --strict refuses the app";
            return false;
        }
        passed.push_back("codesign-strict");
    }

    if (wants("minos-matches")) {
        // Every Mach-O in the app: no slice may need a newer macOS than the
        // app says it runs on, and the executable carries every arch asked for.
        size_t n = 0;
        for (auto it = fs::recursive_directory_iterator(L.root, ec); !ec && it != fs::recursive_directory_iterator();
             it.increment(ec)) {
            if (!it->is_regular_file()) continue;
            const auto bytes = readBytes(it->path());
            if (!pkg::isMachO(bytes)) continue;
            const std::string rel = fs::relative(it->path(), L.root, ec).generic_string();
            const std::string bad = pkg::checkMachO(bytes, rel, c.target.minOs,
                                                    it->path() == L.executable ? c.target.archs : std::vector<std::string>{});
            if (!bad.empty()) {
                why = bad;
                return false;
            }
            ++n;
        }
        passed.push_back("minos-matches (" + std::to_string(n) + " binaries <= " + c.target.minOs.text() + ")");
    }

    if (wants("max-glibc")) {
        std::vector<fs::path> files = {L.executable};
        for (auto& e : fs::directory_iterator(L.libraries, ec))
            if (e.is_regular_file() && e.path() != L.executable) files.push_back(e.path());
        std::string highest;
        for (const fs::path& f : files) {
            std::string found;
            const std::string bad = pkg::checkGlibc(readBytes(f), f.filename().string(), c.target.minOs, found);
            if (!found.empty()) {
                pkg::OsVersion a, b;
                int cmp = 1;
                if (!highest.empty() && pkg::parseOsVersion("glibc-" + found, a) &&
                    pkg::parseOsVersion("glibc-" + highest, b))
                    pkg::compareOsVersion(a, b, cmp);
                if (cmp > 0) highest = found;   // 2.34 > 2.4: compared as numbers, not text
            }
            if (bad.empty()) continue;
            // On this machine it runs; that is all `local` promises.
            if (c.target.channel == "local") say("note: " + bad + " (fine for the local channel)");
            else { why = bad; return false; }
        }
        passed.push_back("max-glibc (" + (highest.empty() ? std::string("none") : highest) + ")");
    }

    if (wants("rpath-origin")) {
        std::string rp;
        if (!pkg::elfRunpath(readBytes(L.executable), rp) || rp.find("$ORIGIN/lib") == std::string::npos) {
            why = "the executable's RUNPATH is '" + rp + "', not $ORIGIN/lib: libraries beside it would not load";
            return false;
        }
        passed.push_back("rpath-origin");
    }

    if (wants("authenticode")) {
        if (c.identity.empty()) {
            say("authenticode: skipped, the game is unsigned");
        } else {
            if (!runTool(c, c.tool_signtool, {"verify", "/pa", L.executable.string()}).ok) {
                why = "signtool verify refuses " + L.executable.filename().string();
                return false;
            }
            passed.push_back("authenticode");
        }
    }

    const bool fromRoot = wants("runs-from-root-cwd"), fromOther = wants("runs-from-other-cwd");
    if (fromRoot || fromOther) {
        const auto before = pkg::treeDigest(L.root);
        fs::path cwd = fs::path(L.root.root_path());
        if (fromOther) {
            cwd = c.work / "run-from-here";
            fs::create_directories(cwd, ec);
        }
        const std::string r = runGame(c, cwd);
        if (r.rfind("skip:", 0) == 0) {
            say("running the game: " + r);
        } else if (!r.empty()) {
            why = r;
            return false;
        } else {
            passed.push_back(fromRoot ? "runs-from-root-cwd" : "runs-from-other-cwd");
            if (wants("bundle-unchanged-after-run")) {
                const std::string diff = pkg::treeDifference(before, pkg::treeDigest(L.root));
                if (!diff.empty()) {
                    why = "the game wrote inside its package (" + diff +
                          "): saves, settings and caches belong in the user folder (macos.bundle-read-only)";
                    return false;
                }
                passed.push_back("bundle-unchanged-after-run");
            }
        }
    }
    return true;
}

// What this machine can build, for a host's Build window (WO-131): every
// profile, whether it builds here, and its channels. The tool, not its host,
// reads the profiles, so a host never goes out of step with them.
static int listTargets(const fs::path& engineRoot) {
    std::map<std::string, pkg::Profile> profiles;
    std::string why;
    if (!pkg::loadProfiles(engineRoot / "src" / "tools" / "packaging" / "platforms", profiles, why)) {
        std::fprintf(stderr, "engine_build: the platform profiles are broken: %s\n", why.c_str());
        return addon::exitCode(addon::Exit::Failed);
    }
    nlohmann::json out = {{"host", hostPlatform()}, {"platforms", nlohmann::json::array()}};
    for (const auto& [id, p] : profiles) {
        std::string whyNot;
        if (p.status != "target") whyNot = "not built yet";
        else if (id != hostPlatform()) whyNot = "needs a " + id + " machine";
        nlohmann::json channels = nlohmann::json::array();
        for (const auto& [name, ch] : p.channels)
            channels.push_back({{"name", name}, {"built", ch.status.empty()}, {"needs", ch.needs}});
        out["platforms"].push_back({{"id", id}, {"buildable", whyNot.empty()}, {"whyNot", whyNot},
                                    {"defaultChannel", p.defaultChannel}, {"minOs", p.minOsDefault},
                                    {"channels", channels}});
    }
    std::printf("%s\n", out.dump(2).c_str());
    return addon::exitCode(addon::Exit::Ran);
}

// --help prints this to stdout and exits 0; a usage error, to stderr with
// exit 2 (WO-063).
static int usage(std::FILE* to = stderr) {
    std::fprintf(to,
        "usage: engine_build <project-dir> [--dist <dir>] [options]\n"
        "       engine_build --addon-manifest | --list-targets\n"
        "\n"
        "  --dist <dir>            where the game goes: <dir>/<platform>/ (default <project>/dist)\n"
        "  --platform <p>          the platform to build for (default: this one). The\n"
        "                          provider choice is checked for it first\n"
        "  --channel <c>           how it ships: local (default), direct, steam, ... as\n"
        "                          the platform's profile lists. Overrides project.json\n"
        "  --flavour client|server the flavour (default: client)\n"
        "  --no-run                verify without starting the game (no display here)\n"
        "  --explain-providers     print the provider choice for the target and why\n"
        "                          every other provider was not used, then exit\n"
        "  --json                  with --explain-providers: as JSON\n"
        "  --addon-result=<path>   write the machine-readable result there\n"
        "  --strict                make warnings fatal: each one is a defect in the\n"
        "                          shipped game. CI passes it\n"
        "  --conformance           build the player with --conformance (the provider\n"
        "                          suites against what it linked). For CI's test\n"
        "                          packages only: never ship one (WO-093)\n"
        "  --addon-manifest        print this tool's Add-on manifest and exit\n"
        "  --list-targets          print, as JSON, every platform, whether this machine\n"
        "                          builds it, and its channels; then exit\n"
        "  -h, --help              this text\n"
        "\n"
        "Secrets come from the environment, never a file: ENGINE_SECRET_MACOS_IDENTITY\n"
        "(a codesign identity), ENGINE_SECRET_MACOS_NOTARY_PROFILE (a notarytool keychain\n"
        "profile), ENGINE_SECRET_WINDOWS_SIGNING (a certificate's SHA-1 thumbprint).\n");
    return to == stdout ? 0 : addon::exitCode(addon::Exit::Usage);
}

static int toolMain(int argc, char** argv) {
    stdoutLive();

    std::string projectArg, distArg, channelArg;
    Ctx c;
    c.platform = hostPlatform();
    c.flavour = "client";
    bool explain = false, explainJson = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--addon-manifest") { emitManifest(); return addon::exitCode(addon::Exit::Ran); }
        if (a == "--list-targets")   return listTargets(ENGINE_SOURCE_ROOT);
        if (a == "--help" || a == "-h") return usage(stdout);
        if (a == "--strict")         { g_strict = true; continue; }
        if (a == "--explain-providers") { explain = true; continue; }
        if (a == "--json")           { explainJson = true; continue; }
        if (a == "--conformance")    { c.conformance = true; continue; }
        if (a == "--no-run")         { c.noRun = true; continue; }
        if (a == "--platform" || a == "--flavour" || a == "--channel" || a == "--dist") {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "engine_build: %s needs a value\n", a.c_str());
                return usage();
            }
            (a == "--platform" ? c.platform : a == "--flavour" ? c.flavour : a == "--channel" ? channelArg : distArg) =
                argv[++i];
            continue;
        }
        if (a.rfind("--addon-result=", 0) == 0) {
            g_resultPath = a.substr(15);
            if (g_resultPath.empty()) {
                std::fprintf(stderr, "engine_build: --addon-result= needs a path\n");
                return usage();
            }
            continue;
        }
        if (!a.empty() && a[0] == '-') {
            std::fprintf(stderr, "engine_build: unknown option '%s'\n", a.c_str());
            return usage();
        }
        if (projectArg.empty()) projectArg = a;
        else {
            std::fprintf(stderr, "engine_build: unexpected argument '%s'\n", a.c_str());
            return usage();
        }
    }
    if (projectArg.empty()) return usage();

    c.project = fs::absolute(projectArg).lexically_normal();
    c.dist = distArg.empty() ? c.project / "dist" : fs::absolute(distArg).lexically_normal();
    // Removed before any work, so a result file never outlives the run that
    // wrote it. Never a directory: the path is the caller's.
    if (!g_resultPath.empty()) {
        std::error_code rc;
        if (!fs::is_directory(fs::symlink_status(g_resultPath, rc))) fs::remove(g_resultPath, rc);
    }
    c.engineRoot = ENGINE_SOURCE_ROOT;
    c.selfDir = fs::absolute(argv[0]).parent_path();   // the dev build dir
    // MissingInput, not Usage: the command line was fine, the input was not.
    if (!fs::exists(c.project / "project.json")) {
        std::fprintf(stderr, "engine_build: no project.json at %s\n", c.project.string().c_str());
        return addon::exitCode(addon::Exit::MissingInput);
    }

    // ── preflight: providers first, then the platform ─────────────────────
    stageBegin("preflight");
    {
        std::string why;
        if (!loadProviderInputs(c.engineRoot, c.pin, why)) return failed("reading the provider manifests failed: " + why);
        if (!c.pin.platforms.count(c.platform)) {
            std::string known;
            for (const auto& [n, p] : c.pin.platforms) known += (known.empty() ? "" : ", ") + n;
            std::fprintf(stderr, "engine_build: unknown platform '%s' (known: %s)\n", c.platform.c_str(), known.c_str());
            return usage();
        }
        if (c.flavour != "client" && c.flavour != "server") {
            std::fprintf(stderr, "engine_build: unknown flavour '%s' (client, server)\n", c.flavour.c_str());
            return usage();
        }
        try {
            std::ifstream f(c.project / "project.json");
            c.proj = nlohmann::json::parse(f);
            if (auto it = c.proj.find("providers"); it != c.proj.end()) c.pin.providers = *it;
            if (auto it = c.proj.find("rhi"); it != c.proj.end()) c.pin.rhi = *it;   // WO-089
        } catch (const std::exception& e) {
            return failed(std::string("bad project.json: ") + e.what());
        }
        c.pin.target = {c.platform, c.flavour};
    }
    c.providers = provsel::resolve(c.pin);
    if (explain) {
        if (explainJson) std::printf("%s\n", provsel::explainJson(c.providers).dump(2).c_str());
        else             std::printf("%s", provsel::explainText(c.providers).c_str());
        return c.providers.ok() ? finish(addon::Verdict::Ok) : finish(addon::Verdict::Fail, c.providers.refusals.front());
    }
    if (!c.providers.ok()) {
        std::fprintf(stderr, "%s", provsel::explainText(c.providers).c_str());
        std::string why = c.providers.refusals.front();
        for (size_t i = 1; i < c.providers.refusals.size(); ++i) why += "; " + c.providers.refusals[i];
        return failed("the provider choice is refused for " + c.platform + " " + c.flavour + ": " + why);
    }
    std::printf("%s", provsel::explainText(c.providers).c_str());
    if (c.platform != hostPlatform())
        return failed("this machine (" + std::string(hostPlatform()) + ") cannot build for " + c.platform +
                      ": there is no toolchain for it here. The choice above is valid; "
                      "--explain-providers checks any platform");
    if (c.flavour == "server")
        return failed("building a server needs a server player, and none exists yet. The server "
                      "choice above is valid; --explain-providers --flavour server checks it");
    for (const provsel::KindResult& k : c.providers.kinds) {
        c.selected += (c.selected.empty() ? "" : ";") + k.kind + "=" + k.chosen;
        if (k.kind == "renderer") c.renderer = k.chosen;
    }
    if (!channelArg.empty()) {
        if (!c.proj.contains("build") || !c.proj["build"].is_object()) c.proj["build"] = nlohmann::json::object();
        c.proj["build"]["platforms"][c.platform]["channel"] = channelArg;
    }
    c.outDir = c.dist / c.platform;
    c.work = c.project / ".cache" / "build" / c.platform;
    {
        std::string why;
        if (!preflight(c, why)) return failed(why);
    }
    {
        std::error_code ec;
        fs::create_directories(c.work, ec);
        fs::create_directories(c.outDir, ec);
        try {
            if (fs::is_regular_file(c.work / "state.json")) c.state = nlohmann::json::parse(readText(c.work / "state.json"));
        } catch (...) {
            c.state = nlohmann::json::object();   // a damaged state only costs a full build
        }
        if (!c.state.is_object()) c.state = nlohmann::json::object();
    }
    auto saveState = [&] { writeText(c.work / "state.json", c.state.dump(2) + "\n"); };
    say("project: " + c.project.string());
    say("output:  " + c.outDir.string());
    stageDone("preflight");

    // ── cook ───────────────────────────────────────────────────────────────
    stageBegin("cook");
    if (run(Cmd{c.selfDir / exeName("engine_cook"), {c.project.string()}}) != 0)
        return failed("cook failed — fix assets first");
    stageDone("cook");

    // ── compile ────────────────────────────────────────────────────────────
    stageBegin("compile");
    {
        std::string why;
        if (!compile(c, why)) return failed(why);
    }
    stageDone("compile", "ok: " + fs::relative(c.shipTree, c.engineRoot).generic_string() + ", " +
                             std::to_string(c.kits.size()) + " kit(s)");

    // ── pack ───────────────────────────────────────────────────────────────
    stageBegin("pack");
    {
        std::string detail, why;
        if (!pack(c, detail, why)) return failed(why);
        saveState();
        stageDone("pack", detail);
    }

    // ── stage, sign, package ───────────────────────────────────────────────
    // The shipped project.json: kits point at the layout's libraries, and the
    // project's own "build" block travels with it (the runtime reads appId for
    // the user folder).
    nlohmann::json shipped = c.proj;
    shipped["build"] = {{"appId", c.settings.appId}, {"name", c.settings.name}, {"version", c.settings.version},
                        {"executable", c.settings.executable}, {"company", c.settings.company}};
    for (const Kit& k : c.kits) shipped["kits"][k.index]["module"] = pkg::kitModulePath(c.layout, k.built.filename().string());
    // A kit's editor part never ships (eng_editor.h, DR-0032).
    for (auto& kit : shipped["kits"]) if (kit.is_object()) kit.erase("editor");
    const std::string projectText = shipped.dump(2) + "\n";
    const std::string lockText = providersLock(c).dump(2) + "\n";
    const std::string key = outputsKey(c, projectText, lockText);
    bool unchanged = c.state.value("outputs", "") == key && fs::exists(c.layout.root) &&
                     c.state.value("layout", "") == digestKey(pkg::treeDigest(c.layout.root));
    for (const auto& p : c.state.value("packages", nlohmann::json::array()))
        unchanged = unchanged && fs::is_regular_file(p.get<std::string>());
    if (unchanged) {
        for (const auto& p : c.state["packages"]) c.packages.push_back(p.get<std::string>());
        stageDone("stage", "skipped: unchanged");
        stageDone("sign", "skipped: unchanged");
        stageDone("package", "skipped: unchanged");
    } else {
        stageBegin("stage");
        std::string why, detail;
        if (!stageLayout(c, projectText, lockText, why)) return failed(why);
        stageDone("stage", "ok: " + c.layout.root.filename().string());
        stageBegin("sign");
        if (!sign(c, detail, why)) return failed(why);
        stageDone("sign", detail);
        stageBegin("package");
        if (!package(c, why)) return failed(why);
        std::string names;
        for (const auto& p : c.packages) names += (names.empty() ? "" : ", ") + p.filename().string();
        stageDone("package", "ok: " + names);
        c.state["outputs"] = key;
        c.state["layout"] = digestKey(pkg::treeDigest(c.layout.root));
        c.state["packages"] = nlohmann::json::array();
        for (const auto& p : c.packages) c.state["packages"].push_back(p.string());
        saveState();
    }

    // ── verify ─────────────────────────────────────────────────────────────
    stageBegin("verify");
    {
        std::vector<std::string> passed;
        std::string why;
        if (!verify(c, passed, why)) return failed("verify: " + why);
        std::string list;
        for (const auto& p : passed) list += (list.empty() ? "" : ", ") + p;
        stageDone("verify", "ok: " + (list.empty() ? std::string("nothing to check") : list));
    }

    // Where things are: a caller runs, uploads or reveals these, so each must
    // arrive exactly or the build fails naming it.
    const uintmax_t total = treeBytes(c.layout.root);
    for (const auto& [k, p] : std::vector<std::pair<const char*, fs::path>>{
             {"DIST", c.outDir}, {"APP", c.layout.root}, {"PLAYER", c.layout.executable}, {"CONTENT", c.layout.content}})
        if (!recordPath(k, p)) return failed(std::string("the ") + k + " path holds characters the result cannot carry: " + p.string());
    for (const auto& p : c.packages)
        if (!recordPath("PACKAGE", p)) return failed("the package path holds characters the result cannot carry: " + p.string());
    g_report.record("BYTES", std::to_string(total));

    std::printf("\n[engine_build] DONE — %s (%.1f MB)\n", c.layout.root.string().c_str(), total / (1024.0 * 1024.0));
    for (const auto& p : c.packages) std::printf("  package: %s\n", p.string().c_str());
    if (g_warnings > 0)
        std::fprintf(stderr,
                     "[engine_build] %d warning(s) — each one is a defect in the SHIPPED game, not a style "
                     "note. Pass --strict to make them fatal.\n",
                     g_warnings);
    return finish(addon::Verdict::Ok);
}

int main(int argc, char** argv) {
    return cliGuardedMain("engine_build", 4, [&] { return toolMain(argc, argv); });
}
