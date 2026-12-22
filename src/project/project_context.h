#pragma once
#include "core/json_read.h"
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <set>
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
        std::string editor;   // the kit's editor part (eng_editor.h, WO-137); empty: none. Never shipped.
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
    bool                  lastSceneNamed = false;   // project.json says "lastScene"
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
    // What in project.json is not what it should be, each naming the file and
    // the key (load()): not JSON, not an object, a key of the wrong type. The
    // project does not start with any, and save() does not write over it.
    std::vector<std::string> errors;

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

        // Preserve keys we don't model (e.g. "engine", "template") by loading
        // the existing file first and overwriting only the fields we own.
        // Never over a file it could not read (WO-107): what it holds would be
        // replaced by defaults, and a hand-edited file lost.
        if (!errors.empty()) {
            std::fprintf(stderr, "[Project] not saved: %s\n", errorText().c_str());
            return false;
        }
        nlohmann::json j = nlohmann::json::object();
        {
            std::ifstream in(projectRoot / "project.json");
            if (in) {
                try {
                    j = jsonread::parseBounded(in);
                } catch (const std::exception& e) {
                    std::fprintf(stderr, "[Project] not saved: %s is not JSON (%s)\n",
                                 (projectRoot / "project.json").string().c_str(), e.what());
                    return false;
                }
                if (!j.is_object()) {
                    std::fprintf(stderr, "[Project] not saved: %s is not a JSON object\n",
                                 (projectRoot / "project.json").string().c_str());
                    return false;
                }
            }
        }
        j["name"]        = name;
        j["version"]     = version;
        j["assetRoot"]   = std::filesystem::relative(assetsRoot, projectRoot).generic_string();   // / on every OS
        j["lastScene"]   = lastScene;
        nlohmann::json jk = nlohmann::json::array();
        for (const auto& k : kits) {
            nlohmann::json e = {{"name", k.name}, {"module", k.module},
                                {"enabled", k.enabled}};
            if (!k.requiresKits.empty()) e["requires"] = k.requiresKits;
            if (!k.editor.empty()) e["editor"] = k.editor;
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

        // Only what changed is written (WO-142). The file as it is read again
        // says what each key means now; a key whose meaning did not change keeps
        // its text, absent or hand-formatted. Nothing changed: the file is not
        // touched, so a save without an edit is no diff. A key that changed is
        // written in place, the file's own key order kept (ordered_json).
        const std::filesystem::path path = projectRoot / "project.json";
        nlohmann::ordered_json out = nlohmann::ordered_json::object();
        std::vector<std::string> changed;
        if (std::error_code ec; std::filesystem::exists(path, ec)) {
            const ProjectContext was = load(projectRoot);
            std::ifstream in(path);
            out = nlohmann::ordered_json::parse(in, nullptr, false);
            if (!was.errors.empty() || !out.is_object()) out = nlohmann::ordered_json::object();
            auto sameKits = [](const std::vector<Kit>& a, const std::vector<Kit>& b) {
                if (a.size() != b.size()) return false;
                for (size_t i = 0; i < a.size(); ++i)
                    if (a[i].name != b[i].name || a[i].module != b[i].module || a[i].editor != b[i].editor ||
                        a[i].enabled != b[i].enabled || a[i].requiresKits != b[i].requiresKits) return false;
                return true;
            };
            auto differs = [&](const char* key, bool d) { if (d) changed.push_back(key); };
            differs("name", was.name != name);
            differs("version", was.version != version);
            differs("assetRoot", was.assetsRoot.lexically_normal() != std::filesystem::weakly_canonical(assetsRoot).lexically_normal());
            differs("lastScene", was.lastScene != lastScene);
            differs("kits", !sameKits(was.kits, kits));
            differs("extensions", was.extensions.raw != extensions.raw);
            differs("providers", was.providers.raw != providers.raw ||
                                 (providers.raw.is_null() && (was.providers.physics != providers.physics ||
                                                              was.providers.scripting != providers.scripting ||
                                                              was.providers.audio != providers.audio)));
            differs("rhi", was.rhi != rhi);
            differs("window", was.window.mode != window.mode || was.window.width != window.width ||
                              was.window.height != window.height || was.window.resizable != window.resizable ||
                              was.window.userModeChange != window.userModeChange);
            differs("graphics", was.graphics.shadowResolution != graphics.shadowResolution ||
                                was.graphics.maxFps != graphics.maxFps || was.graphics.vsync != graphics.vsync ||
                                was.graphics.unfocusedMaxFps != graphics.unfocusedMaxFps);
            differs("scripting", was.scripting.timeLimitSeconds != scripting.timeLimitSeconds);
            if (changed.empty() && was.errors.empty()) return true;
        } else {
            for (auto it = j.begin(); it != j.end(); ++it) changed.push_back(it.key());
        }
        for (const std::string& key : changed) {
            if (j.contains(key)) out[key] = nlohmann::ordered_json::parse(j[key].dump());
            else out.erase(key);
        }

        // Folders only for a save that happens: a refused one leaves nothing.
        std::filesystem::create_directories(projectRoot);
        std::filesystem::create_directories(projectRoot / "scenes");
        std::ofstream f(path, std::ios::binary);   // committed: the same bytes on Windows
        f << out.dump(2);
        return f.good();
    }

    // Load from a project folder (must contain project.json; one without is
    // an error, and nothing is made).
    //
    // Each key is read on its own (WO-107): one of the wrong type is an error
    // naming it (`errors`), and every other key is still read. A project with
    // errors does not start (the runtime, the C API and engine_cook refuse it
    // by name) and is never saved over. An unknown key, or a value clamped
    // into range, is a warning on stderr.
    static ProjectContext load(const std::filesystem::path& root) {
        ProjectContext ctx;
        ctx.projectRoot = std::filesystem::weakly_canonical(root);

        auto pjPath = ctx.projectRoot / "project.json";
        if (std::filesystem::exists(pjPath)) {
            Reader r{pjPath.string(), ctx.errors};
            nlohmann::json j;
            try {
                std::ifstream in(pjPath);
                j = jsonread::parseBounded(in);   // BUG-0122
            } catch (const std::exception& e) {
                r.error(std::string("is not JSON: ") + e.what());
            }
            if (ctx.errors.empty() && !j.is_object()) r.error("is not a JSON object");
            if (!ctx.errors.empty()) {
                ctx.assetsRoot = ctx.projectRoot / "assets";
                return ctx;
            }
            r.known(j, "", {"name", "version", "engine", "template", "assetRoot", "lastScene", "kits",
                            "providers", "rhi", "extensions", "graphics", "window", "scripting", "build"});
            ctx.name      = r.str(j, "", "name", "Untitled Project");
            ctx.version   = (int)r.num(j, "", "version", 1, -1e9, 1e9);
            ctx.lastScene = r.str(j, "", "lastScene", "scenes/main.scene");
            ctx.lastSceneNamed = j.contains("lastScene");
            const std::string ar = r.str(j, "", "assetRoot", "assets");
            ctx.assetsRoot = std::filesystem::weakly_canonical(ctx.projectRoot / ar);
            {
                std::error_code ec;
                if (j.contains("assetRoot") && !std::filesystem::is_directory(ctx.assetsRoot, ec))
                    r.warn("\"assetRoot\" names " + ctx.assetsRoot.string() + ", which is not a directory");
            }
            r.str(j, "", "engine", "");
            r.str(j, "", "template", "");
            if (auto p = j.find("providers"); p != j.end())
                ctx.providers.raw = *p;    // resolved, and checked, at startup
            if (auto x = j.find("rhi"); x != j.end())
                ctx.rhi = *x;              // checked at startup (WO-089)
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
            if (const nlohmann::json* g = r.object(j, "", "graphics")) {
                r.known(*g, "graphics.", {"shadowResolution", "maxFps", "unfocusedMaxFps", "vsync"});
                // VALIDATED, because the cost is quadratic and the failure is
                // not a crash but a machine that quietly runs out of VRAM: a
                // stray 16384 here would ask for 1 GB of shadow map. Clamped to
                // a sane range and rounded DOWN to a power of two (GPUs want
                // POT depth targets; a typo like 2000 becomes 1024, never
                // something the driver rejects), each said.
                ctx.graphics.maxFps = r.num(*g, "graphics.", "maxFps", 0.0, 0.0, 1e6);
                ctx.graphics.unfocusedMaxFps = r.num(*g, "graphics.", "unfocusedMaxFps", 0.0, 0.0, 1e6);
                ctx.graphics.vsync = r.boolean(*g, "graphics.", "vsync", true);
                const uint32_t want = (uint32_t)r.num(*g, "graphics.", "shadowResolution",
                                                      ctx.graphics.shadowResolution, 256, 8192);
                uint32_t pot = 256;
                while (pot * 2 <= want) pot *= 2;
                if (pot != want)
                    r.warn("\"graphics.shadowResolution\" " + std::to_string(want) +
                           " is not a power of two; " + std::to_string(pot) + " is used");
                ctx.graphics.shadowResolution = pot;
            }
            if (auto wb = j.find("window"); wb != j.end()) {
                ctx.window.raw = *wb;
                if (const nlohmann::json* w = r.object(j, "", "window")) {
                    r.known(*w, "window.", {"mode", "width", "height", "resizable", "userModeChange"});
                    const std::string m = r.str(*w, "window.", "mode", "windowed");
                    if (m == "windowed") ctx.window.mode = Window::Mode::Windowed;
                    else if (m == "borderless_fullscreen") ctx.window.mode = Window::Mode::BorderlessFullscreen;
                    else if (m == "exclusive_fullscreen") ctx.window.mode = Window::Mode::ExclusiveFullscreen;
                    else r.warn("\"window.mode\" \"" + m + "\" is not one it has (windowed, "
                                "borderless_fullscreen, exclusive_fullscreen); windowed is used");
                    ctx.window.width  = (uint32_t)r.num(*w, "window.", "width", 0, 0, 16384);
                    ctx.window.height = (uint32_t)r.num(*w, "window.", "height", 0, 0, 16384);
                    if (!ctx.window.width || !ctx.window.height) ctx.window.width = ctx.window.height = 0;
                    ctx.window.resizable = r.boolean(*w, "window.", "resizable", true);
                    ctx.window.userModeChange = r.boolean(*w, "window.", "userModeChange", true);
                }
            }
            if (const nlohmann::json* sc = r.object(j, "", "scripting")) {
                r.known(*sc, "scripting.", {"timeLimitSeconds"});
                ctx.scripting.timeLimitSeconds =
                    r.num(*sc, "scripting.", "timeLimitSeconds", ctx.scripting.timeLimitSeconds, 0.0, 86400.0);
            }
            if (auto it = j.find("kits"); it != j.end()) {
                std::set<std::string> kitNames;   // every kit's, loaded or not
                if (!it->is_array()) {
                    r.error("\"kits\" is " + Reader::kind(*it) + ", and it is a list of kits");
                } else {
                    for (size_t i = 0; i < it->size(); ++i) {
                        const nlohmann::json& jk = (*it)[i];
                        const std::string where = "kits[" + std::to_string(i) + "].";
                        if (!jk.is_object()) {
                            r.error("\"kits[" + std::to_string(i) + "]\" is " + Reader::kind(jk) +
                                    ", and it is a kit's object");
                            continue;
                        }
                        r.known(jk, where, {"name", "module", "editor", "enabled", "requires"});
                        Kit k;
                        const size_t before = ctx.errors.size();
                        k.name    = r.str(jk, where, "name", "");
                        k.module  = r.str(jk, where, "module", "");
                        k.editor  = r.str(jk, where, "editor", "");
                        k.enabled = r.boolean(jk, where, "enabled", true);
                        if (auto q = jk.find("requires"); q != jk.end()) {
                            if (!q->is_array()) {
                                r.error("\"" + where + "requires\" is " + Reader::kind(*q) +
                                        ", and it is a list of kit names");
                            } else {
                                for (const auto& dep : *q) {
                                    if (dep.is_string()) k.requiresKits.push_back(dep.get<std::string>());
                                    else r.error("\"" + where + "requires\" holds " + dep.dump() +
                                                 ", which is not a kit name");
                                }
                            }
                        }
                        if (ctx.errors.size() != before) continue;
                        // Names are unique (eng_module.h): the kit host keys by them.
                        // Every name read is counted, a kit skipped below too,
                        // so a duplicate is found whichever of the two loads.
                        if (!k.name.empty() && !kitNames.insert(k.name).second) {
                            r.error("\"" + where + "name\" \"" + k.name + "\" is an earlier kit's too: a "
                                    "kit's name is its own");
                            continue;
                        }
                        if (k.module.empty()) {
                            r.warn("\"" + where + "module\" is missing or empty; the kit is not loaded");
                            continue;
                        }
                        ctx.kits.push_back(std::move(k));
                    }
                }
            }
        } else {
            // Not a project, and not made into one (WO-107): only `engine_project
            // create` (project_scaffold.h) makes a project, and only when asked.
            ctx.assetsRoot = ctx.projectRoot / "assets";
            ctx.errors.push_back(ctx.projectRoot.string() + ": no project.json here (a project is made with "
                                 "`engine_project create`)");
        }
        return ctx;
    }

    // What `errors` says, as one line: "<file>: <error>; <error>".
    std::string errorText() const {
        std::string out;
        for (const auto& e : errors) out += (out.empty() ? "" : "; ") + e;
        return out;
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

    // The nearest directory holding a project.json, from `start` up to the
    // file system's root; empty when there is none.
    static std::filesystem::path findUp(const std::filesystem::path& start) {
        namespace fs = std::filesystem;
        std::error_code ec;
        fs::path dir = fs::absolute(start, ec).lexically_normal();
        if (ec) return {};
        while (true) {
            if (fs::is_regular_file(dir / "project.json", ec)) return dir;
            if (!dir.has_parent_path() || dir.parent_path() == dir) return {};
            dir = dir.parent_path();
        }
    }

    // When no project is named: the last one opened, while it is still one;
    // then a dev layout's (the executable's parent); then the nearest found up
    // from the current directory. A directory without a project.json is never
    // made into a project here (WO-107): none found is an empty context, and
    // the caller says so.
    static ProjectContext autoDetect() {
        namespace fs = std::filesystem;
        std::error_code ec;
        auto last = loadLastProjectPath();
        if (!last.empty() && fs::is_regular_file(last / "project.json", ec))
            return load(last);
        const fs::path dev = getExeDir() / "..";
        if (fs::is_regular_file(dev / "project.json", ec) && fs::is_directory(dev / "assets", ec))
            return load(dev);
        const fs::path found = findUp(fs::current_path(ec));
        return found.empty() ? ProjectContext{} : load(found);
    }

private:
    // load()'s reads: each key checked for its type, the error or warning
    // naming the file and the key (`where` is its parent's path, "graphics.").
    struct Reader {
        std::string file;
        std::vector<std::string>& errors;
        static std::string kind(const nlohmann::json& v) {
            switch (v.type()) {
                case nlohmann::json::value_t::null: return "null";
                case nlohmann::json::value_t::object: return "an object";
                case nlohmann::json::value_t::array: return "a list";
                case nlohmann::json::value_t::string: return "a string (" + v.dump() + ")";
                case nlohmann::json::value_t::boolean: return "a boolean (" + v.dump() + ")";
                default: return v.is_number() ? "a number (" + v.dump() + ")" : "not a value";
            }
        }
        void error(const std::string& what) { errors.push_back(file + ": " + what); }
        void warn(const std::string& what) const {
            std::fprintf(stderr, "[Project] warning: %s: %s\n", file.c_str(), what.c_str());
        }
        void wrong(const std::string& where, const char* key, const nlohmann::json& v, const char* wanted) {
            error("\"" + where + key + "\" is " + kind(v) + ", and it is " + wanted);
        }
        void known(const nlohmann::json& o, const std::string& where, std::initializer_list<const char*> keys) const {
            for (auto it = o.begin(); it != o.end(); ++it)
                if (std::none_of(keys.begin(), keys.end(), [&](const char* k) { return it.key() == k; }))
                    warn("\"" + where + it.key() + "\" is not a key it reads; it is ignored");
        }
        std::string str(const nlohmann::json& o, const std::string& where, const char* key, const char* def) {
            auto it = o.find(key);
            if (it == o.end()) return def;
            if (!it->is_string()) { wrong(where, key, *it, "a string"); return def; }
            return it->get<std::string>();
        }
        bool boolean(const nlohmann::json& o, const std::string& where, const char* key, bool def) {
            auto it = o.find(key);
            if (it == o.end()) return def;
            if (!it->is_boolean()) { wrong(where, key, *it, "true or false"); return def; }
            return it->get<bool>();
        }
        // Read as a double and range-checked before it becomes an integer:
        // 1e300 converted straight to int is undefined (UBSan, BUG-0118).
        double num(const nlohmann::json& o, const std::string& where, const char* key, double def, double lo,
                   double hi) {
            auto it = o.find(key);
            if (it == o.end()) return def;
            if (!it->is_number()) { wrong(where, key, *it, "a number"); return def; }
            const double v = it->get<double>();
            if (v != v) return def;
            const double c = std::clamp(v, lo, hi);
            if (c != v)
                warn("\"" + where + key + "\" " + it->dump() + " is outside " + jsonNum(lo) + " to " + jsonNum(hi) +
                     "; " + jsonNum(c) + " is used");
            return c;
        }
        static std::string jsonNum(double d) { return nlohmann::json(d).dump(); }
        // An object, or null with the error said when it is not one.
        const nlohmann::json* object(const nlohmann::json& o, const std::string& where, const char* key) {
            auto it = o.find(key);
            if (it == o.end()) return nullptr;
            if (!it->is_object()) { wrong(where, key, *it, "an object"); return nullptr; }
            return &*it;
        }
    };

    // Never throws, unlike the fs::canonical it used to call itself.
    static std::filesystem::path getExeDir() {
        namespace fs = std::filesystem;
        const fs::path exe = engine::os::executablePath();
        if (!exe.empty()) return exe.parent_path();
        std::error_code ec;
        return fs::current_path(ec);
    }
};
