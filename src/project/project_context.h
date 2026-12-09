#pragma once
#include "core/json_read.h"
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>
#include <fstream>
#include <nlohmann/json.hpp>

#include "core/os/os_system.h"

struct ProjectContext {
    // A reusable C++ gameplay kit this project plugs in (FPS controller, IK,
    // water, ...). Kits live in their own repos, built ON the engine; the game
    // names the module here and the runtime dlopens it lazily at Play.
    //   module — path to the loadable .so, absolute or relative to projectRoot
    //   enabled — skip the load without deleting the entry
    //   requiresKits — names of kits that must LOAD BEFORE this one (JSON key
    //     "requires"). Ordering only — kits never link each other's code; this
    //     exists for service-publish patterns where A must start before B reads.
    struct Kit {
        std::string name;
        std::string module;
        bool        enabled = true;
        std::vector<std::string> requiresKits;
    };

    // Engine service providers — WHICH implementation fills each engine
    // service slot, as project data ("providers" in project.json). Swapping
    // physics/audio/scripting is a project setting, not a host-code edit:
    // hosts add the chosen ones from the provider registry (WO-076,
    // runtime/provider_registry.h; the build's list is plugins/stock_providers.cpp).
    //   physics:   "jolt" (default) | "none"
    //   scripting: "lua"  (default) | "none"
    //   audio:     "miniaudio" (default) | "none"
    //   renderer:  "forward-bgfx" | "forward-wgpu" (WO-146; macOS) |
    //              "forward-librhi" (WO-090; macOS) | "none";
    //              empty means the engine's default
    //              (forward-bgfx, or none with no display or in a server build)
    // Each value is a name, or an object choosing per target (WO-086):
    //   "renderer": { "default": "forward-bgfx", "web": "web", "server": "none" }
    // `raw` is the block as written; the runtime resolves it for the machine it
    // runs on (project/provider_resolve.h) into the four names below. A name
    // this build does not have, a kind the engine does not know, or a target
    // key that is not one is refused at startup, by name (DR-0035).
    struct Providers {
        nlohmann::json raw;                    // as written; null: no block
        std::string physics   = "jolt";        // resolved for this machine
        std::string scripting = "lua";
        std::string audio     = "miniaudio";
        std::string renderer;                  // empty until resolved
    };

    // Graphics quality — project data, because the right answer depends on the
    // machine the GAME ships to, not on the machine it was built on.
    //
    // shadowResolution is the single biggest VRAM lever in the engine. The
    // shadow map is one square depth texture, so cost is resolution² × 4 bytes:
    //     1024 →   4 MB      2048 →  16 MB
    //     4096 →  64 MB      8192 → 256 MB
    // It was hardcoded at 4096, which by itself was 90% of a shipped game's
    // 71 MB GPU footprint — more than every mesh and texture combined, and
    // instantly fatal on an integrated GPU with a ~128 MB budget.
    struct Graphics {
        // 2048 (16 MB) is a deliberate default: sharp enough for a normal
        // scene, ~4x cheaper than what shipped before. Drop to 1024 for
        // low-spec targets; raise only with a measurement to justify it.
        uint32_t shadowResolution = 2048;
        // Frame-rate cap; 0 = the display's refresh. With vsync it is rounded
        // down to the refresh divided by a whole number (frame_pacer.h).
        double maxFps = 0;
        // Cap while the window is not focused; 0 = the same as focused.
        double unfocusedMaxFps = 0;
        // false: frames are not held for the display (tearing is possible), and
        // a cap is used as it is. With no cap there is no limit.
        bool vsync = true;
    };

    struct Scripting {
        // How long one call into a script may run before it is stopped, in
        // seconds (WO-108). 0: no limit, for stepping through it in a debugger.
        double timeLimitSeconds = 2.0;
    };

    // Component namespaces the project's scenes use beyond the engine core
    // ("extensions" in project.json; scene/extensions.h). `required` ones missing
    // at simulation start refuse it by name; `used` ones missing are warned
    // about once. `raw` is the block as written, saved back as it was.
    struct Extensions {
        nlohmann::json           raw;        // null: no block
        std::vector<std::string> required;
        std::vector<std::string> used;
        // What in the block is not what it should be, as written: a block that
        // is not an object, an unknown key, a list that is not a list of names.
        // A required extension written wrongly would otherwise never be checked,
        // so the simulation refuses to start, by name (DR-0035).
        std::vector<std::string> malformed;
    };

    // The game's window ("window" in project.json): how a game made from the
    // project opens it (engGetProjectWindowDesc, eng_window.h), and what the
    // editor's Game View shows as the game's screen during Play. All optional:
    //   "mode": "windowed" (default) | "borderless_fullscreen" | "exclusive_fullscreen"
    //   "width", "height": the windowed size; 0 or absent, the default
    //   "resizable": false fixes a windowed size (ENG_WINDOW_FIXED_SIZE)
    //   "userModeChange": false, the player cannot leave the mode with the
    //     OS's fullscreen button or shortcuts (ENG_WINDOW_NO_USER_MODE_CHANGE):
    //     a game that is fullscreen only
    // A mode it does not know, or a size out of range, is said and ignored.
    struct Window {
        enum class Mode { Windowed, BorderlessFullscreen, ExclusiveFullscreen };
        nlohmann::json raw;                 // as written; null: no block
        Mode     mode = Mode::Windowed;
        uint32_t width = 0, height = 0;
        bool     resizable = true;
        bool     userModeChange = true;
        bool fullscreen() const { return mode != Mode::Windowed; }
        static const char* modeName(Mode m) {
            return m == Mode::BorderlessFullscreen ? "borderless_fullscreen"
                 : m == Mode::ExclusiveFullscreen  ? "exclusive_fullscreen"
                                                   : "windowed";
        }
    };

    std::filesystem::path projectRoot;   // folder containing project.json
    std::filesystem::path assetsRoot;    // projectRoot/assets by default
    std::string           name          = "Untitled Project";
    std::string           lastScene     = "scenes/main.scene";
    int                   version       = 1;
    std::vector<Kit>      kits;          // plugged-in gameplay kits (see Kit)
    Providers             providers;     // engine service selection (see above)
    // The graphics backend order, per platform (WO-089, core/device_select.h):
    //   "rhi": { "windows": ["d3d12", "vulkan"], "linux": ["vulkan"] }
    // As written; null: no block, each platform takes its own order. Checked
    // at engine_build, and again at startup before the renderer is made.
    nlohmann::json        rhi;
    Scripting             scripting;
    Graphics              graphics;      // quality knobs (see above)
    Extensions            extensions;    // required and used (see above)
    Window                window;        // the game's window (see above)

    bool valid() const {
        return !assetsRoot.empty()
            && std::filesystem::is_directory(assetsRoot);
    }

    std::string resolve(const std::string& rel) const {
        auto full = assetsRoot / rel;
        return std::filesystem::exists(full)
            ? std::filesystem::weakly_canonical(full).string()
            : full.string();
    }

    // ---- Persistence ------------------------------------------------

    // Save project.json into projectRoot.
    bool save() const {
        if (projectRoot.empty()) return false;
        std::filesystem::create_directories(projectRoot);
        std::filesystem::create_directories(projectRoot / "scenes");

        // Preserve keys we don't model (e.g. "engine", "template") by loading
        // the existing file first and overwriting only the fields we own.
        nlohmann::json j;
        {
            std::ifstream in(projectRoot / "project.json");
            if (in) { try { in >> j; } catch (...) { j = nlohmann::json::object(); } }
        }
        j["name"]        = name;
        j["version"]     = version;
        j["assetRoot"]   = std::filesystem::relative(assetsRoot, projectRoot).string();
        j["lastScene"]   = lastScene;
        nlohmann::json jk = nlohmann::json::array();
        for (const auto& k : kits) {
            nlohmann::json e = {{"name", k.name}, {"module", k.module},
                                {"enabled", k.enabled}};
            if (!k.requiresKits.empty()) e["requires"] = k.requiresKits;
            jk.push_back(std::move(e));
        }
        j["kits"] = std::move(jk);
        if (!extensions.raw.is_null()) j["extensions"] = extensions.raw;
        // The block as written, so per-target choices survive a save; a project
        // that never had one gets today's names.
        if (!providers.raw.is_null()) j["providers"] = providers.raw;
        else j["providers"] = {{"physics",   providers.physics},
                               {"scripting", providers.scripting},
                               {"audio",     providers.audio}};
        if (!rhi.is_null()) j["rhi"] = rhi;
        // Written as the fields say, but only for a project that has a block
        // or a window that is not the default, so other files keep theirs.
        if (!window.raw.is_null() || window.mode != Window::Mode::Windowed || window.width ||
            window.height || !window.resizable || !window.userModeChange) {
            nlohmann::json w = window.raw.is_object() ? window.raw : nlohmann::json::object();
            w["mode"] = Window::modeName(window.mode);
            if (window.width && window.height) { w["width"] = window.width; w["height"] = window.height; }
            else { w.erase("width"); w.erase("height"); }
            w["resizable"] = window.resizable;
            w["userModeChange"] = window.userModeChange;
            j["window"] = std::move(w);
        }
        j["graphics"]  = {{"shadowResolution", graphics.shadowResolution}};
        // Written only when set, so a project without a cap keeps its file.
        if (graphics.maxFps > 0)          j["graphics"]["maxFps"] = graphics.maxFps;
        if (!graphics.vsync)              j["graphics"]["vsync"] = false;
        if (graphics.unfocusedMaxFps > 0) j["graphics"]["unfocusedMaxFps"] = graphics.unfocusedMaxFps;
        if (scripting.timeLimitSeconds != Scripting{}.timeLimitSeconds)
            j["scripting"] = {{"timeLimitSeconds", scripting.timeLimitSeconds}};

        std::ofstream f(projectRoot / "project.json");
        f << j.dump(2);
        return f.good();
    }

    // Load from a project folder (must contain project.json).
    static ProjectContext load(const std::filesystem::path& root) {
        ProjectContext ctx;
        ctx.projectRoot = std::filesystem::weakly_canonical(root);

        auto pjPath = ctx.projectRoot / "project.json";
        if (std::filesystem::exists(pjPath)) {
            try {
                std::ifstream _pjf(pjPath);
            nlohmann::json j = jsonread::parseBounded(_pjf);   // BUG-0122
                ctx.name       = j.value("name",      "Untitled Project");
                // Numbers are read as double and range-checked before they
                // become integers: 1e300 converted straight to int is undefined
                // (UBSan, BUG-0118).
                auto bounded = [](const nlohmann::json& o, const char* key, double def, double lo, double hi) {
                    auto it = o.find(key);
                    if (it == o.end()) return def;
                    const double v = it->get<double>();   // not a number: type_error, as before
                    return v != v ? def : std::clamp(v, lo, hi);
                };
                ctx.version    = (int)bounded(j, "version", 1, -1e9, 1e9);
                ctx.lastScene  = j.value("lastScene", "scenes/main.scene");
                std::string ar = j.value("assetRoot", "assets");
                ctx.assetsRoot = std::filesystem::weakly_canonical(ctx.projectRoot / ar);
                if (auto p = j.find("providers"); p != j.end())
                    ctx.providers.raw = *p;    // resolved, and checked, at startup
                if (auto r = j.find("rhi"); r != j.end())
                    ctx.rhi = *r;              // checked at startup (WO-089)
                if (auto x = j.find("extensions"); x != j.end()) {
                    ctx.extensions.raw = *x;
                    // Names only. Anything else is recorded in `malformed`, and
                    // the simulation refuses to start with it, by name; an
                    // unknown name is what the check at simulation start reports.
                    auto& bad = ctx.extensions.malformed;
                    auto names = [&](const char* key, std::vector<std::string>& out) {
                        auto it = x->find(key);
                        if (it == x->end()) return;
                        if (!it->is_array()) {
                            bad.push_back(std::string("\"") + key + "\" is not a list of names");
                            return;
                        }
                        for (const auto& n : *it) {
                            if (n.is_string() && !n.get<std::string>().empty())
                                out.push_back(n.get<std::string>());
                            else
                                bad.push_back(std::string("\"") + key + "\" holds " + n.dump() +
                                              ", which is not an extension name");
                        }
                    };
                    if (!x->is_object()) {
                        bad.push_back("the block is not an object of \"required\" and \"used\"");
                    } else {
                        for (auto it = x->begin(); it != x->end(); ++it)
                            if (it.key() != "required" && it.key() != "used")
                                bad.push_back("\"" + it.key() + "\" is not a key it has "
                                              "(\"required\", \"used\")");
                        names("required", ctx.extensions.required);
                        names("used",     ctx.extensions.used);
                    }
                }
                if (auto g = j.find("graphics"); g != j.end() && g->is_object()) {
                    // VALIDATED, because the cost is quadratic and the failure
                    // is not a crash but a machine that quietly runs out of
                    // VRAM: a stray 16384 here would ask for 1 GB of shadow
                    // map. Clamped to a sane range and rounded DOWN to a power
                    // of two (GPUs want POT depth targets; a typo like 2000
                    // becomes 1024, never something the driver rejects).
                    ctx.graphics.maxFps = std::max(0.0, g->value("maxFps", 0.0));
                    ctx.graphics.unfocusedMaxFps = std::max(0.0, g->value("unfocusedMaxFps", 0.0));
                    ctx.graphics.vsync = g->value("vsync", true);
                    uint32_t r = (uint32_t)bounded(*g, "shadowResolution",
                                                   ctx.graphics.shadowResolution, 256, 8192);
                    if (r < 256)  r = 256;
                    if (r > 8192) r = 8192;
                    uint32_t pot = 256;
                    while (pot * 2 <= r) pot *= 2;
                    ctx.graphics.shadowResolution = pot;
                }
                if (auto wb = j.find("window"); wb != j.end()) {
                    ctx.window.raw = *wb;
                    if (!wb->is_object()) {
                        std::fprintf(stderr, "[Project] \"window\" is not an object; the default window is used\n");
                    } else {
                        const std::string m = wb->value("mode", std::string("windowed"));
                        if (m == "windowed") ctx.window.mode = Window::Mode::Windowed;
                        else if (m == "borderless_fullscreen") ctx.window.mode = Window::Mode::BorderlessFullscreen;
                        else if (m == "exclusive_fullscreen") ctx.window.mode = Window::Mode::ExclusiveFullscreen;
                        else std::fprintf(stderr, "[Project] window mode \"%s\" is not one it has (windowed, "
                                                  "borderless_fullscreen, exclusive_fullscreen); windowed is used\n",
                                          m.c_str());
                        ctx.window.width  = (uint32_t)bounded(*wb, "width", 0, 0, 16384);
                        ctx.window.height = (uint32_t)bounded(*wb, "height", 0, 0, 16384);
                        if (!ctx.window.width || !ctx.window.height) ctx.window.width = ctx.window.height = 0;
                        ctx.window.resizable = wb->value("resizable", true);
                        ctx.window.userModeChange = wb->value("userModeChange", true);
                    }
                }
                if (auto s = j.find("scripting"); s != j.end() && s->is_object())
                    ctx.scripting.timeLimitSeconds = bounded(*s, "timeLimitSeconds",
                        ctx.scripting.timeLimitSeconds, 0.0, 86400.0);
                if (auto it = j.find("kits"); it != j.end() && it->is_array()) {
                    for (const auto& jk : *it) {
                        Kit k;
                        k.name    = jk.value("name",    std::string{});
                        k.module  = jk.value("module",  std::string{});
                        k.enabled = jk.value("enabled", true);
                        if (auto r = jk.find("requires"); r != jk.end() && r->is_array())
                            for (const auto& dep : *r)
                                if (dep.is_string()) k.requiresKits.push_back(dep.get<std::string>());
                        if (!k.module.empty()) ctx.kits.push_back(std::move(k));
                    }
                }
            } catch (const std::exception& e) {
                // Still not refused (WO-107), but no longer silent: what was
                // read before the error is kept, the rest is defaults.
                std::fprintf(stderr, "[Project] %s: %s; the rest of it is ignored\n",
                             pjPath.string().c_str(), e.what());
                ctx.assetsRoot = ctx.projectRoot / "assets";
            }
        } else {
            // New project — create default layout
            ctx.assetsRoot = ctx.projectRoot / "assets";
            std::filesystem::create_directories(ctx.assetsRoot);
            std::filesystem::create_directories(ctx.projectRoot / "scenes");
            ctx.save();
        }
        return ctx;
    }

    // Cross-platform user home directory (HOME on Unix/macOS, USERPROFILE or
    // HOMEDRIVE+HOMEPATH on Windows; "." as a last resort).
    static std::filesystem::path homeDir() {
#if defined(_WIN32)
        if (const char* up = getenv("USERPROFILE")) return up;
        const char* hd = getenv("HOMEDRIVE");
        const char* hp = getenv("HOMEPATH");
        if (hd && hp) return std::filesystem::path(hd) / hp;
        return ".";
#else
        const char* h = getenv("HOME");
        return h ? std::filesystem::path(h) : std::filesystem::path(".");
#endif
    }

    // Last-opened project stored in user home for quick resume.
    static std::filesystem::path lastProjectFile() {
        auto dir = homeDir() / ".engine";
        std::filesystem::create_directories(dir);
        return dir / "last_project.txt";
    }

    void saveAsLastProject() const {
        std::ofstream f(lastProjectFile());
        f << projectRoot.string();
    }

    static std::filesystem::path loadLastProjectPath() {
        auto p = lastProjectFile();
        if (!std::filesystem::exists(p)) return {};
        std::ifstream f(p);
        std::string path;
        std::getline(f, path);
        return path.empty() ? std::filesystem::path{} : std::filesystem::path{path};
    }

    // Legacy fallback — used when no project is specified.
    static ProjectContext autoDetect() {
        auto last = loadLastProjectPath();
        if (!last.empty() && std::filesystem::is_directory(last))
            return load(last);

        // Dev layout: exe is in build/, project root is one level up
        namespace fs = std::filesystem;
        const fs::path exeDir = getExeDir();
        const fs::path dev    = exeDir / "..";
        if (fs::is_directory(dev / "assets"))
            return load(dev);

        return load(fs::current_path());
    }

private:
    // Never throws, unlike the fs::canonical it used to call itself.
    static std::filesystem::path getExeDir() {
        namespace fs = std::filesystem;
        const fs::path exe = engine::os::executablePath();
        if (!exe.empty()) return exe.parent_path();
        std::error_code ec;
        return fs::current_path(ec);
    }
};
