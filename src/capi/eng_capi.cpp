// ── eng_capi — the engine's C API over today's internals (WO-070) ────────────
//
// One C API is the engine's only public boundary (DR-0028). This file is its
// first implemented part: create the engine, step it, run it, and control the
// main window. It sits over EngineRuntime and IPlatform; nothing in them is
// exposed. Every entry point catches every exception: none may cross a C
// boundary (from Rust or Zig that is undefined behaviour).
//
// This version's limits, each refused by name rather than ignored (DR-0035):
// one window, created before the first engStep; VSYNC presentation only; no
// frame limit (WO-061); no module list; no log callback.
#include <eng/engine.h>
#include "core/content/content_mount.h"
#include "core/content/user_folder.h"
#include "capi/eng_internal.h"
#include "core/utf8.h"
#if ENGINE_WITH_GAME_UI
#include <libgui.h>   // libgui_procs.inc names its functions
#endif
#include "capi/eng_live.h"

#include "core/logger.h"
#include "core/os/os_system.h"
#include "plugins/stock_plugins.h"
#include "project/project_context.h"
#include "runtime/input/input_system.h"
#include "runtime/platform/headless_platform.h"
#include "runtime/platform/platform.h"
#include "runtime/runtime.h"
#include "runtime/module_loader.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include "engine_providers_built.h"   // ENGINE_PROVIDER_RENDERER_* (WO-085)
#if ENGINE_PROVIDER_RENDERER_FORWARD_BGFX
#include "render/bgfx_renderer_provider.h"   // forward-bgfx behind the contract (WO-099)
#endif
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <new>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

thread_local std::string t_lastError = "no error";

EngResult fail(EngResult code, std::string msg) {
    t_lastError = std::move(msg);
    return code;
}

template <class R, class F>
R guard(R onError, F&& f) noexcept {
    try {
        return f();
    } catch (const std::bad_alloc&) {
        t_lastError = "out of memory inside the engine";
    } catch (const std::exception& e) {
        t_lastError = std::string("internal error: ") + e.what();
    } catch (...) {
        t_lastError = "internal error: an exception reached the C boundary";
    }
    return onError;
}

// Copy a struct the engine fills: the caller's struct_size says how much is theirs.
template <class T>
void writeOut(T* out, T full) {
    full.struct_size = out->struct_size;
    std::memcpy(out, &full, std::min<size_t>(out->struct_size, sizeof(T)));
}

// A struct the engine fills must say how big the caller's copy is. An unset
// struct_size (0) would get nothing written while the call reported success.
template <class T>
bool badOut(const T* out) {
    if (out->struct_size >= sizeof(uint32_t)) return false;
    t_lastError = "the output struct's struct_size is not set (start it with ENG_INIT)";
    return true;
}

// Read a struct the caller fills: only struct_size bytes, the rest zero.
template <class T>
bool readIn(const T* in, T& out) {
    out = T{};
    if (!in || in->struct_size < sizeof(uint32_t)) return false;
    std::memcpy(&out, in, std::min<size_t>(in->struct_size, sizeof(T)));
    return true;
}

// Before 1.0 every minor version may break (engine-api.md §6), so the exact
// version is required; an unset one (0) is refused at every version.
const char* versionMismatch(uint32_t v) {
    if (v == 0) return "api_version is not set: build the EngEngineDesc with ENG_INIT and set "
                       "api_version = ENG_API_VERSION";
    if ((v >> 16) != ENG_API_VERSION_MAJOR) return "built against a different major version of the engine API";
    if ((v & 0xFFFFu) > ENG_API_VERSION_MINOR) return "built against a newer engine API than this library";
    if (ENG_API_VERSION_MAJOR == 0 && (v & 0xFFFFu) != ENG_API_VERSION_MINOR)
        return "built against a different 0.x engine API; before 1.0 every minor version is breaking";
    return nullptr;
}

constexpr size_t kEventQueueLimit = 256;

} // namespace

struct EngEngine : englive::Quarantined {
    EngEngine() : registered(englive::g_engines.add(this)) {}
    ~EngEngine() { englive::g_engines.remove(this); }
    EngEngine(const EngEngine&) = delete;
    EngEngine& operator=(const EngEngine&) = delete;
    const bool registered;
    std::string appName = "engine";
    std::string projectPath;
    content::MountHold mount;   // the project's packs, while the engine lives
    std::string projectTitle;   // engGetProjectWindowDesc's title, kept while the engine lives
    std::vector<std::pair<std::string, std::string>> providerChoices;   // overrides of project.json
    EngPacing   pacing = ENG_PACING_ENGINE;

    std::unique_ptr<IPlatform>     platform;  // created at once: monitors are listable before a window
    IPlatform*                     plat = nullptr;
    std::unique_ptr<EngineRuntime> rt;
    bool started = false, headless = false, quit = false;

    bool     windowAlive = false;
    uint32_t windowGeneration = 0;
    uint32_t windowFlags = 0;
    bool     windowHdr = false;

    std::deque<EngEvent> events;
    uint32_t             dropped = 0;
    std::chrono::steady_clock::time_point created = std::chrono::steady_clock::now();
    std::chrono::steady_clock::time_point last;
    bool     firstStep = true;
    // Headless pacing: when the next frame is due, on a grid of steps so a
    // sleep that overshoots is made up by the next one.
    std::chrono::steady_clock::time_point headlessDue;
    uint64_t frame = 0;
    EngWorld* world = nullptr;   // eng_world.cpp's, while a handle is held

    // EngEngineDesc.modules, in list order (eng_module.h). The desc is the
    // module's and outlives the engine; d is what was read of it.
    struct Module {
        EngModuleDesc d{};
        std::string name;
        void* state = nullptr;
        void* worldState = nullptr;
        bool loaded = false, worldStarted = false;
    };
    std::vector<Module> modules;
    bool inModuleCall = false;   // a callback is running: no world created or destroyed under it
    bool   capSet = false;       // engSetFrameCap, kept for a start that has not happened yet
    double capFps = 0, unfocusedCapFps = 0;
    // The stand-in a host gives its project's kits (engInternalMakeHostEngine):
    // the runtime is the host's, and so are the frame and the window.
    EngineRuntime* host = nullptr;
    std::function<void()> onQuit;
    uint32_t busy = 0;           // inside a start, a frame or the end: a kit's code may be running
    bool inRun = false;          // engRun is looping: engDestroyEngine would free it under the loop

    EngWindow windowHandle() const { return windowAlive ? ((windowGeneration << 8) | 1u) : 0; }
    bool validWindow(EngWindow w) const { return windowAlive && w == windowHandle(); }
};

namespace {

// on_unload for every module loaded, in reverse.
void unloadModules(EngEngine* e) {
    for (auto it = e->modules.rbegin(); it != e->modules.rend(); ++it) {
        if (!it->loaded) continue;
        it->loaded = false;
        if (!it->d.on_unload) continue;
        e->inModuleCall = true;
        const std::string threw = engInternalThrown([&] { it->d.on_unload(e, it->state); });
        e->inModuleCall = false;
        if (!threw.empty()) LOG_ERROR("Kit", "module '%s': on_unload threw %s", it->name.c_str(), threw.c_str());
    }
}

EngResult checkEngine(const EngEngine* e) {
    if (!e) return fail(ENG_ERROR_INVALID_ARGUMENT, "engine is NULL");
    switch (englive::g_engines.check(e)) {
    case englive::State::Live: return ENG_OK;
    case englive::State::WrongThread:
        return fail(ENG_ERROR_WRONG_THREAD, "an engine is used only on the thread that made it");
    case englive::State::Unknown: break;
    }
    return fail(ENG_ERROR_STALE_HANDLE, "not a live engine (it has been destroyed)");
}
// For what only a program does, and only between frames.
EngResult frameIsYours(const EngEngine* e, const char* call) {
    if (e->host) return fail(ENG_ERROR_REFUSED, std::string(call) + " refused: the frame and the window are the host's (the editor), not the kit's");
    if (e->busy) return fail(ENG_ERROR_REFUSED, std::string(call) + " refused: called from inside a frame, or while the engine starts or ends");
    return ENG_OK;
}
struct Busy {
    EngEngine* e;
    explicit Busy(EngEngine* engine) : e(engine) { ++e->busy; }
    ~Busy() { --e->busy; }
};
EngResult checkWindow(EngEngine* e, EngWindow w) {
    if (EngResult r = checkEngine(e); r != ENG_OK) return r;
    if (w == 0) return fail(ENG_ERROR_INVALID_ARGUMENT, "window is 0 (none)");
    if (!e->validWindow(w)) return fail(ENG_ERROR_STALE_HANDLE, "that window no longer exists");
    return ENG_OK;
}

// Starts the runtime: with the window described, or headless. What
// engine_player does at boot: providers by name, plugins attached, kits loaded
// in place (a C API engine never hot-reloads, DR-0032), the project's cooked
// scene loaded, simulation started.
EngResult start(EngEngine* e, const EngWindowDesc* wd) {
    if (EngResult r = frameIsYours(e, "starting the engine"); r != ENG_OK) return r;
    Busy busy(e);
    EngineConfig cfg;
    // No title given: a project's name (the runtime's own default), else the app.
    cfg.title = (wd && wd->title) ? wd->title : (e->projectPath.empty() ? e->appName : std::string());
    cfg.width  = (wd && wd->width)  ? (int)wd->width  : 1280;
    cfg.height = (wd && wd->height) ? (int)wd->height : 720;
    cfg.startHidden = wd && (wd->flags & ENG_WINDOW_HIDDEN);
    cfg.hdrOutput = wd && (wd->flags & ENG_WINDOW_HDR_IF_AVAILABLE);
    cfg.defaultScene = false;
    cfg.openAssetDatabase = false;
    cfg.enableProfiler = false;
    if (e->projectPath.empty()) cfg.autoDetectProject = false;
    else cfg.projectRoot = e->projectPath;

    std::unique_ptr<IPlatform> platform;
    if (wd) platform = std::move(e->platform);
    else    platform = std::make_unique<HeadlessPlatform>();
    IPlatform* plat = platform.get();

    auto rt = std::make_unique<EngineRuntime>();
    // Any failure from here on: shut what started down, and give the engine a
    // fresh platform, so it is exactly as before the call (the window path
    // handed its platform to the runtime).
    auto abandon = [&](EngResult code, std::string why) {
        rt->shutdown();
        rt.reset();
        e->windowAlive = false;
        e->headless = false;
        if (wd) e->platform = makeDefaultPlatform();
        e->plat = e->platform.get();
        return fail(code, std::move(why));
    };
    cfg.providerOverrides = e->providerChoices;
    // The frame goes behind EngRendererProvider (WO-099): forward-bgfx draws
    // a window's when the project chooses it, and a headless engine's goes to
    // `none`, which draws nothing.
    cfg.rendererContract = true;
    cfg.contractRenderer = engInternalGameRenderer();
    if (!rt->init(cfg, std::move(platform))) {
        if (!rt->bootError().empty()) {
            std::string why = rt->bootError();
            return abandon(ENG_ERROR_NOT_FOUND, std::move(why));
        }
        return abandon(ENG_ERROR_UNSUPPORTED, wd ? "the window could not be created on this platform"
                                                 : "the engine could not start headless");
    }
    // Before any kit starts: one may ask for the window.
    e->plat = plat;
    e->headless = (wd == nullptr);
    if (wd) {
        e->windowAlive = true;
        ++e->windowGeneration;
        e->windowHdr = cfg.hdrOutput;
    }
    if (!e->projectPath.empty() && !rt->hasProject())
        return abandon(ENG_ERROR_NOT_FOUND, "no project.json at " + e->projectPath);

    // Code-first: no input.json, so the default actions, or nothing would move.
    if (!rt->hasProject()) rt->inputManager().loadDefaultBindings();

    // Both backends (BUG-0260: SDL3 had none, so a program's player could
    // not move; the window input source had landed for SDL3 and the editor
    // used it).
    if (wd) {
        InputSystem::get().init(plat->backendWindowHandle());
        // SDL3 has one event queue, the platform's: the wheel and text reach
        // the input source only through this hook (as in the editor).
        plat->setNativeEventHook([](const void* ev) { InputSystem::get().processNativeEvent(ev); });
    }
    if (!addProviders(*rt)) {
        std::string why = rt->bootError();
        return abandon(ENG_ERROR_NOT_FOUND, std::move(why));
    }
    // A frame that would show the last one again is not drawn, and the loop
    // waits for input instead (runtime/still_frame.h): an idle screen costs
    // a frame a second, not sixty.
    rt->setDrawOnlyOnChange(true);
    engInternalHostLua(rt.get());   // `eng` in scripts: before the scripting provider attaches
    rt->attachPlugins();
    rt->kits().setReloadPolicy(modload::ModuleLibrary::Reload::Never);
    engInternalHostCModules(rt.get(), e);   // a project's C kits load beside its C++ ones

    if (rt->hasProject()) {
        const std::string stem = fs::path(rt->project().lastScene).stem().string();
        const std::string cookedRel = "scenes/" + stem + ".cooked";
        if (rt->sceneService().loadScene(cookedRel.c_str()) == 0)
            return abandon(ENG_ERROR_NOT_FOUND, "the cooked scene " + cookedRel + " failed to load");
    }
    // Refused (a required extension missing, DR-0035): the game does not run
    // without what it needs, and the reason reaches the caller.
    if (!rt->startSimulation())
        return abandon(ENG_ERROR_REFUSED, rt->simulationError().empty()
                       ? std::string("the simulation did not start") : rt->simulationError());
    // A kit project.json names that did not load: the game would run without
    // its code, and a player said "no errors" and exited 0 (BUG-0177).
    if (rt->kits().anyFailed()) {
        std::string why;
        for (const KitHost::KitStatus& s : rt->kits().status()) {
            if (s.state != KitHost::KitStatus::State::FileNotFound &&
                s.state != KitHost::KitStatus::State::LoadFailed) continue;
            why += (why.empty() ? "" : "; ") + ("kit '" + s.name + "' did not load: " + s.message +
                                               " (" + s.resolvedPath.string() + ")");
        }
        return abandon(ENG_ERROR_NOT_FOUND, std::move(why));
    }

    if (e->capSet) rt->setFrameCap(e->capFps, e->unfocusedCapFps);
    e->rt = std::move(rt);
    e->started = true;
    return ENG_OK;
}

EngEvent blankEvent(EngEngine* e, EngEventType t, EngWindow w) {
    EngEvent ev{};
    ev.struct_size = sizeof(EngEvent);
    ev.type = t;
    ev.window = w;
    ev.time_seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - e->created).count();
    return ev;
}

void queue(EngEngine* e, const EngEvent& ev) {
    if (e->events.size() >= kEventQueueLimit) { e->events.pop_front(); ++e->dropped; }
    e->events.push_back(ev);
}

// After a pump: the platform's window events into the C queue.
void gather(EngEngine* e) {
    if (!e->started || e->headless || !e->plat) return;
    std::vector<WindowEvent> evs;
    e->plat->takeWindowEvents(evs);
    const EngWindow w = e->windowHandle();
    for (const WindowEvent& we : evs) {
        using T = WindowEvent::Type;
        EngEvent ev{};
        switch (we.type) {
        case T::CloseRequested: ev = blankEvent(e, ENG_EVENT_WINDOW_CLOSE_REQUESTED, w); break;
        case T::Closed:         ev = blankEvent(e, ENG_EVENT_WINDOW_CLOSED, w); break;
        case T::Resized:
            ev = blankEvent(e, ENG_EVENT_WINDOW_RESIZED, w);
            ev.width = (uint32_t)we.width; ev.height = (uint32_t)we.height; ev.a = we.a; ev.b = we.b;
            break;
        case T::Moved:          ev = blankEvent(e, ENG_EVENT_WINDOW_MOVED, w); ev.x = we.x; ev.y = we.y; break;
        case T::FocusChanged:   ev = blankEvent(e, ENG_EVENT_WINDOW_FOCUS_CHANGED, w); ev.a = we.a; break;
        case T::MinimisedChanged: ev = blankEvent(e, ENG_EVENT_WINDOW_MINIMISED_CHANGED, w); ev.a = we.a; break;
        case T::ModeChanged:    ev = blankEvent(e, ENG_EVENT_WINDOW_MODE_CHANGED, w); ev.a = we.a; break;
        case T::MonitorChanged: ev = blankEvent(e, ENG_EVENT_WINDOW_MONITOR_CHANGED, w); ev.monitor = we.monitor; break;
        }
        queue(e, ev);
    }
}

WindowMode toMode(EngWindowMode m) {
    return m == ENG_WINDOW_MODE_BORDERLESS_FULLSCREEN ? WindowMode::BorderlessFullscreen
         : m == ENG_WINDOW_MODE_EXCLUSIVE_FULLSCREEN  ? WindowMode::ExclusiveFullscreen
                                                      : WindowMode::Windowed;
}

const char* modeName(EngWindowMode m) {
    return m == ENG_WINDOW_MODE_BORDERLESS_FULLSCREEN ? "borderless fullscreen"
         : m == ENG_WINDOW_MODE_EXCLUSIVE_FULLSCREEN  ? "exclusive fullscreen" : "windowed";
}

// Display modes cross the C API in pixels; the platform says what one of its
// modes is measured in. Monitor 0 means "the one the window is on".
float monitorScale(EngEngine* e, uint32_t id) {
    const std::vector<MonitorDesc> ms = e->plat->monitors();
    if (id == 0) {
        WindowState s;
        if (e->plat->windowState(s)) id = s.monitor;
    }
    for (const MonitorDesc& m : ms)
        if (m.id == id || (id == 0 && m.primary)) return m.modePixelScale > 0 ? m.modePixelScale : 1.0f;
    return 1.0f;
}

EngResult applyMode(EngEngine* e, EngWindowMode mode, EngMonitor monitor, const EngDisplayMode* ex) {
    if (mode > ENG_WINDOW_MODE_EXCLUSIVE_FULLSCREEN)
        return fail(ENG_ERROR_INVALID_ARGUMENT, "unknown window mode " + std::to_string(mode));
    if (mode == ENG_WINDOW_MODE_EXCLUSIVE_FULLSCREEN && !e->plat->canExclusiveFullscreen())
        return fail(ENG_ERROR_UNSUPPORTED, "exclusive fullscreen is not available on this platform");
    DisplayModeDesc d{};
    const DisplayModeDesc* dp = nullptr;
    if (ex && ex->width_pixels > 0) {
        const float s = monitorScale(e, monitor);
        d.width  = (int)std::lround(ex->width_pixels / s);
        d.height = (int)std::lround(ex->height_pixels / s);
        d.refreshMilliHz = (int)ex->refresh_millihertz;
        dp = &d;
    }
    if (!e->plat->setWindowMode(toMode(mode), monitor, dp))
        return fail(monitor ? ENG_ERROR_NOT_FOUND : ENG_ERROR_UNSUPPORTED,
                    std::string("the window could not enter ") + modeName(mode) +
                    (monitor ? " on monitor " + std::to_string(monitor) + " (is it still connected?)" : ""));
    return ENG_OK;
}

EngResult applyFlags(EngEngine* e, EngWindowFlags flags) {
    const EngWindowFlags known = ENG_WINDOW_FIXED_SIZE | ENG_WINDOW_NO_DECORATION | ENG_WINDOW_ALWAYS_ON_TOP |
                                 ENG_WINDOW_HIDDEN | ENG_WINDOW_NO_USER_MODE_CHANGE |
                                 ENG_WINDOW_HANDLE_CLOSE | ENG_WINDOW_HDR_IF_AVAILABLE;
    if (flags & ~known) return fail(ENG_ERROR_INVALID_ARGUMENT, "unknown window flag bits");
    if (((flags & ENG_WINDOW_HDR_IF_AVAILABLE) != 0) != e->windowHdr)
        return fail(ENG_ERROR_UNSUPPORTED, "ENG_WINDOW_HDR_IF_AVAILABLE is chosen when the window is created");
    if (!e->plat->setWindowFlags(flags))
        return fail(ENG_ERROR_UNSUPPORTED, "a window flag could not be applied on this platform "
                                           "(ENG_WINDOW_NO_USER_MODE_CHANGE needs the main thread)");
    e->windowFlags = flags;
    return ENG_OK;
}

} // namespace

extern "C" {

const char* engGetLastErrorMessage(void) { return t_lastError.c_str(); }

// Every C API function by name (eng_procs.inc, generated from the headers by
// scripts/gen_eng_client.py). Linear: a module asks once per function at load.
EngProc engGetProc(const char* name) {
    struct Proc { const char* name; EngProc fn; };
#define ENG_PROC(n) { #n, reinterpret_cast<EngProc>(&n) },
    static const Proc procs[] = {
#include "eng_procs.inc"
#if ENGINE_WITH_GAME_UI
        // libgui's, for a kit's UI (eng_libgui_client.h): the engine's own
        // copy, the one that owns the LibguiUi engUiBeginFrame hands out.
#include "libgui_procs.inc"
#endif
    };
#undef ENG_PROC
    if (!name || engInternalCheckText(name, "function_name") != ENG_OK) return nullptr;
    for (const Proc& p : procs)
        if (std::strcmp(p.name, name) == 0) return p.fn;
    if (EngProc (*more)(const char*) = engInternalExtraProcs()) return more(name);
    return nullptr;
}

uint32_t engGetApiVersion(void) { return ENG_API_VERSION; }

// ── Engine ──────────────────────────────────────────────────────────────────

EngResult engCreateEngine(const EngEngineDesc* in, EngEngine** out) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (!out) return fail(ENG_ERROR_INVALID_ARGUMENT, "out is NULL");
        *out = nullptr;
        EngEngineDesc d;
        if (!readIn(in, d)) return fail(ENG_ERROR_INVALID_ARGUMENT, "desc is NULL or has no struct_size");
        if (const char* why = versionMismatch(d.api_version)) return fail(ENG_ERROR_ABI_MISMATCH, why);
        if (d.reserved0) return fail(ENG_ERROR_INVALID_ARGUMENT, "reserved0 must be zero");
        if (EngResult r = engInternalCheckText(d.app_name, "app_name"); r != ENG_OK) return r;
        if (EngResult r = engInternalCheckText(d.project_path, "project_path"); r != ENG_OK) return r;
        if (d.pacing > ENG_PACING_HOST) return fail(ENG_ERROR_INVALID_ARGUMENT, "unknown pacing value");
        if (d.module_count && !d.modules)
            return fail(ENG_ERROR_INVALID_ARGUMENT, "module_count is not zero but modules is NULL");
        std::vector<EngEngine::Module> mods;
        for (uint32_t i = 0; i < d.module_count; ++i) {
            EngEngine::Module m;
            std::string why;
            if (EngResult r = engInternalReadModule(d.modules[i], "modules[" + std::to_string(i) + "]", m.d, why); r != ENG_OK)
                return fail(r, why);
            m.name = m.d.name;
            for (const EngEngine::Module& o : mods)
                if (o.name == m.name) return fail(ENG_ERROR_INVALID_ARGUMENT, "two modules are named '" + m.name + "'");
            mods.push_back(std::move(m));
        }
        if (d.log_fn) return fail(ENG_ERROR_UNSUPPORTED, "EngEngineDesc.log_fn is not implemented in this version");

        auto e = std::make_unique<EngEngine>();
        if (!e->registered) return fail(ENG_ERROR_OUT_OF_MEMORY, std::to_string(englive::Registry::kMax) + " engines are in use");
        if (d.app_name) e->appName = d.app_name;
        e->pacing = d.pacing;
        if (d.provider_count && !d.providers)
            return fail(ENG_ERROR_INVALID_ARGUMENT, "provider_count is not zero but providers is NULL");
        // Checked against the build's provider list here, so a wrong choice is
        // refused at create rather than at the first step (WO-076).
        providers::Registry known;
        registerStockProviders(known);
        for (uint32_t i = 0; i < d.provider_count; ++i) {
            const EngProviderChoice& c = d.providers[i];
            const std::string kind = c.kind ? c.kind : "", name = c.name ? c.name : "";
            if (c.reserved[0] || c.reserved[1])
                return fail(ENG_ERROR_INVALID_ARGUMENT, "EngProviderChoice.reserved must be zero");
            if (EngResult r = engInternalCheckText(c.kind, "EngProviderChoice.kind"); r != ENG_OK) return r;
            if (EngResult r = engInternalCheckText(c.name, "EngProviderChoice.name"); r != ENG_OK) return r;
            providers::Kind k;
            if (!providers::kindFromName(kind, k))
                return fail(ENG_ERROR_NOT_FOUND, "no provider kind '" + kind + "' (kinds: " +
                                                 providers::allKindNames() + ")");
            std::string why;
            if (!known.resolve(k, name, why)) return fail(ENG_ERROR_NOT_FOUND, why);
            e->providerChoices.emplace_back(kind, name);
        }
        if (d.project_path) {
            e->projectPath = d.project_path;
            // Refused here, by name, rather than at the first step. Existence
            // first: ProjectContext::load creates the project's folders, which
            // must never happen for a path that is not a project.
            if (!fs::exists(fs::path(d.project_path) / "project.json"))
                return fail(ENG_ERROR_NOT_FOUND, std::string("no project.json at ") + d.project_path);
            // The project's packs, when it is a shipped game's content (WO-128):
            // mounted before anything reads, so the scene below is found in them.
            std::string mountWhy;
            if (!e->mount.take(d.project_path, mountWhy))
                return fail(ENG_ERROR_INVALID_ARGUMENT, "the game's content is damaged: " + mountWhy);
            content::installAssetlibReader();
            const ProjectContext p = ProjectContext::load(d.project_path);
            if (!p.errors.empty())   // WO-107: by name, not run as some other project
                return fail(ENG_ERROR_INVALID_ARGUMENT, "the project cannot start: " + p.errorText());
            const std::string stem = fs::path(p.lastScene).stem().string();
            const fs::path cooked = fs::path(d.project_path) / ".cache" / "scenes" / (stem + ".cooked");
            if (!content::mount().exists(cooked))
                return fail(ENG_ERROR_NOT_FOUND, "cooked scene missing: " + cooked.string() +
                                                 " (package the project with engine_build, or open it in the editor once)");
        }
        e->platform = makeDefaultPlatform();
        e->plat = e->platform.get();
        e->modules = std::move(mods);
        // on_load, in order. One failing unloads the ones before it, in
        // reverse, and fails the create with the module's name.
        for (EngEngine::Module& m : e->modules) {
            if (!m.d.on_load) { m.loaded = true; continue; }
            t_lastError.clear();
            e->inModuleCall = true;
            EngResult r = ENG_ERROR_INTERNAL;
            const std::string threw = engInternalThrown([&] { r = m.d.on_load(e.get(), &m.state); });
            e->inModuleCall = false;
            if (!threw.empty()) { r = ENG_ERROR_INTERNAL; t_lastError = "it threw " + threw; }
            if (r != ENG_OK) {
                const std::string why = t_lastError;
                unloadModules(e.get());
                return fail(r, "module '" + m.name + "': on_load failed" + (why.empty() ? "" : ": " + why));
            }
            m.loaded = true;
        }
        *out = e.release();
        return ENG_OK;
    });
}

EngResult engDestroyEngine(EngEngine* e) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (!e) return ENG_OK;
        if (EngResult r = checkEngine(e); r != ENG_OK) return r;
        if (e->inModuleCall) {
            return fail(ENG_ERROR_REFUSED, "engDestroyEngine refused: called from a module's callback");
        }
        if (e->inRun) {   // BUG-0116: engRun would read the freed engine
            return fail(ENG_ERROR_REFUSED, "engDestroyEngine refused: engRun is running (engRequestQuit, then destroy after it returns)");
        }
        if (e->world && engInternalWorldBusy(e->world)) {   // BUG-0116: flecs aborts on a deferred world
            return fail(ENG_ERROR_REFUSED, "engDestroyEngine refused: a system is running or a query iteration is open");
        }
        if (EngResult r = frameIsYours(e, "engDestroyEngine"); r != ENG_OK) return r;
        ++e->busy;   // to the end: a kit stopping now must not step or destroy it again
        if (e->world) {
            engInternalStopModules(e, e->world);
            engInternalDestroyWorld(e->world);
            e->world = nullptr;
        }
        if (e->rt) {
            e->rt->stopSimulation();
            e->rt->shutdown();
        }
        unloadModules(e);
        delete e;
        return ENG_OK;
    });
}

EngBool engIsRunning(const EngEngine* e) {
    return guard<EngBool>(ENG_FALSE, [&]() -> EngBool {
        if (checkEngine(e) != ENG_OK || e->quit) return ENG_FALSE;
        if (e->started && !e->headless && e->plat && e->plat->shouldClose()) return ENG_FALSE;
        return ENG_TRUE;
    });
}

EngResult engRequestQuit(EngEngine* e) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkEngine(e); r != ENG_OK) return r;
        e->quit = true;
        if (e->onQuit) e->onQuit();
        return ENG_OK;
    });
}

EngResult engGetUserDataDir(EngEngine* e, char* buffer, uint32_t capacity, uint32_t* outLength) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkEngine(e); r != ENG_OK) return r;
        if (!outLength) return fail(ENG_ERROR_INVALID_ARGUMENT, "out_length is NULL");
        if (capacity && !buffer) return fail(ENG_ERROR_INVALID_ARGUMENT, "capacity is not zero but buffer is NULL");
        if (e->projectPath.empty()) return fail(ENG_ERROR_NOT_FOUND, "the engine was made without a project");
        const fs::path root = e->projectPath;
        std::string text;
        content::mount().readText(root / "project.json", text);
        const fs::path dir = content::userFolder(root, content::mount().packed(), content::gameIdentity(text));
        if (dir.empty()) return fail(ENG_ERROR_UNSUPPORTED, "the OS gives no per-user folder (HOME is not set)");
        std::error_code ec;
        fs::create_directories(dir, ec);
        if (ec || !fs::is_directory(dir, ec))
            return fail(ENG_ERROR_UNSUPPORTED, "cannot make " + dir.string() + ": " + ec.message());
        const auto u8 = dir.lexically_normal().generic_u8string();   // UTF-8 on every OS
        std::string v(u8.begin(), u8.end());
        while (v.size() > 1 && v.back() == '/') v.pop_back();
        if (v.size() > UINT32_MAX - 1) return fail(ENG_ERROR_INTERNAL, "the path is too long for a uint32_t length");
        *outLength = (uint32_t)v.size();
        if (capacity) {
            const size_t k = std::min<size_t>(v.size(), capacity - 1);
            std::memcpy(buffer, v.data(), k);
            buffer[k] = '\0';
        }
        return ENG_OK;
    });
}

EngResult engPumpEvents(EngEngine* e) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkEngine(e); r != ENG_OK) return r;
        if (EngResult r = frameIsYours(e, "engPumpEvents"); r != ENG_OK) return r;
        if (e->started && e->plat) e->plat->pollEvents();
        gather(e);
        return ENG_OK;
    });
}

EngResult engWaitEvents(EngEngine* e, double timeout) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkEngine(e); r != ENG_OK) return r;
        if (EngResult r = frameIsYours(e, "engWaitEvents"); r != ENG_OK) return r;
        if (std::isnan(timeout)) return fail(ENG_ERROR_INVALID_ARGUMENT, "timeout is NaN");
        if (e->started && !e->headless && e->plat) {
            e->plat->waitEvents(timeout);
            e->plat->pollEvents();   // gathers what the wait delivered
        }
        gather(e);
        return ENG_OK;
    });
}

EngResult engStepWithDelta(EngEngine* e, double dt, EngStepInfo* out) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkEngine(e); r != ENG_OK) return r;
        if (!(dt >= 0.0) || !std::isfinite(dt))
            return fail(ENG_ERROR_INVALID_ARGUMENT, "delta_seconds must be zero or positive, and finite");
        if (out && badOut(out)) return ENG_ERROR_INVALID_ARGUMENT;
        if (EngResult r = frameIsYours(e, "a step"); r != ENG_OK) return r;
        if (e->inModuleCall) return fail(ENG_ERROR_REFUSED, "a step was asked for from a module's callback");
        if (e->quit) return fail(ENG_ERROR_REFUSED, "the engine has quit (engRequestQuit)");
        // BUG-0116: from inside a system it recursed without end; with an
        // iteration open flecs aborts (the world is deferred).
        if (e->world && engInternalWorldBusy(e->world))
            return fail(ENG_ERROR_REFUSED, "a step was asked for from inside a system, or with a query iteration open (engQueryEnd it first)");
        if (!e->started) {
            if (EngResult r = start(e, nullptr); r != ENG_OK) return r;
        }
        Busy busy(e);
        EngineRuntime& rt = *e->rt;
        const uint64_t before = rt.simulationTicks();
        // No pump and no wait here (DR-0030). A minimised window still ticks
        // the simulation; only drawing is skipped.
        rt.frameHousekeeping();
        if (!e->headless) InputSystem::get().processEvents();
        // The renderer behind the contract was made with the world
        // (engCreateWorld); a step before one draws nothing.
        bool present = rt.canPresent();
        if (present) rt.tick((float)dt);
        else         rt.tickNoRender((float)dt);
        rt.frameEnd(present);
        if (rt.frameWasStill()) present = false;   // the last picture stays; none presented
        ++e->frame;
        if (out) {
            EngStepInfo info{};
            info.simulation_steps = (uint32_t)(rt.simulationTicks() - before);
            info.frame = e->frame;
            info.delta_seconds = dt;
            info.interpolation_alpha = 0.0f;   // not exposed by the runtime yet
            info.windows_presented = (!e->headless && present) ? 1u : 0u;
            writeOut(out, info);
        }
        return ENG_OK;
    });
}

EngResult engStep(EngEngine* e, EngStepInfo* out) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkEngine(e); r != ENG_OK) return r;
        // The clock, as frameBegin's: the first frame is 0 so a long start does
        // not become one giant step, and a stall is clamped to 50 ms.
        const auto now = std::chrono::steady_clock::now();
        double dt = e->firstStep ? 0.0 : std::chrono::duration<double>(now - e->last).count();
        if (dt > 0.05) dt = 0.05;
        e->last = now;
        e->firstStep = false;
        const EngResult r = engStepWithDelta(e, dt, out);
        // ENG_PACING_ENGINE: wait out the rest of the frame, here at its end so
        // the host's next pump sees fresh input (WO-061).
        // With ENG_PACING_HOST the host is told when instead.
        if (r != ENG_OK) return r;
        if (e->headless) {
            // Headless, the engine paces to the simulation (WO-124): a frame
            // ends when the next step is due, so each frame is a step in real
            // time, as a server's loop wants. Spinning instead gave frames so
            // short that a thousand of them made almost no step, at a whole
            // core. Host pacing never waits.
            if (e->pacing == ENG_PACING_ENGINE) {
                using namespace std::chrono;
                const auto step = duration_cast<steady_clock::duration>(duration<double>(EngineRuntime::kSimDt));
                const auto at = steady_clock::now();
                // Behind by more than a few steps (a stall, a long first
                // frame): start the grid again rather than race to catch up.
                if (e->headlessDue.time_since_epoch().count() == 0 || at - e->headlessDue > 4 * step)
                    e->headlessDue = at;
                e->headlessDue += step;
                const auto left = duration_cast<nanoseconds>(e->headlessDue - steady_clock::now());
                if (left.count() > 0) engine::os::sleepFor((int64_t)left.count());
            }
            return r;
        }
        double next = 0;
        // A still frame drew nothing: wait for input (or the UI's own wake-up,
        // or the keep-alive), not for the display's next refresh.
        const bool still = e->rt->frameWasStill();
        if (e->pacing == ENG_PACING_ENGINE) { if (still) e->rt->waitWhileStill(); else e->rt->paceFrame(); }
        else if (out)                       next = still ? e->rt->stillWaitSeconds() : e->rt->planNextFrame().seconds();
        if (out) {
            EngStepInfo info{};
            const size_t n = std::min<size_t>(out->struct_size, sizeof info);
            std::memcpy(&info, out, n);
            info.frame_rate = e->rt->frameRate();
            info.next_frame_seconds = next;
            std::memcpy(out, &info, n);
        }
        return r;
    });
}

EngResult engSetFrameCap(EngEngine* e, double fps, double unfocused) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkEngine(e); r != ENG_OK) return r;
        if (!std::isfinite(fps) || fps < 0 || !std::isfinite(unfocused) || unfocused < 0)
            return fail(ENG_ERROR_INVALID_ARGUMENT, "a frame cap must be zero or positive, and finite");
        if (e->host) return fail(ENG_ERROR_REFUSED, "engSetFrameCap refused: the frame is the host's (the editor), not the kit's");
        e->capSet = true;
        e->capFps = fps;
        e->unfocusedCapFps = unfocused;
        if (e->rt) e->rt->setFrameCap(fps, unfocused);
        return ENG_OK;
    });
}

EngResult engRun(EngEngine* e, EngFrameFn frame_fn, void* user) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkEngine(e); r != ENG_OK) return r;
        if (EngResult r = frameIsYours(e, "engRun"); r != ENG_OK) return r;
        if (e->inRun) return fail(ENG_ERROR_REFUSED, "engRun is already running");
        e->inRun = true;
        struct Clear { EngEngine* e; ~Clear() { e->inRun = false; } } clear{e};
        while (engIsRunning(e)) {
            if (EngResult r = engPumpEvents(e); r != ENG_OK) return r;
            // engStep paces (ENG_PACING_ENGINE) and waits while the window is
            // unseen; host pacing never blocks.
            if (frame_fn) frame_fn(user, e);
            if (!engIsRunning(e)) break;
            if (EngResult r = engStep(e, nullptr); r != ENG_OK) return r;
        }
        return ENG_OK;
    });
}

// ── Monitors ───────────────────────────────────────────────────────────────

EngResult engGetWindowCapabilities(EngEngine* e, EngWindowCapabilities* out) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkEngine(e); r != ENG_OK) return r;
        if (!out) return fail(ENG_ERROR_INVALID_ARGUMENT, "out is NULL");
        if (badOut(out)) return ENG_ERROR_INVALID_ARGUMENT;
        EngWindowCapabilities c{};
        const bool display = e->plat && e->plat->windowControl() && !e->plat->monitors().empty() &&
                             !((e->started || e->busy) && e->headless);
        const bool window = display && !e->host;   // the editor's is not the game's
        c.max_windows = window ? 1u : 0u;   // this version: one window
        c.can_exclusive_fullscreen = window && e->plat->canExclusiveFullscreen();
        c.can_borderless_fullscreen = window;
        c.can_resize = window;
        c.can_position = window && e->plat->canPositionWindow();
        c.can_list_monitors = display;
        c.can_capture_cursor = ENG_FALSE;    // no cursor call in this version
        writeOut(out, c);
        return ENG_OK;
    });
}

EngResult engGetMonitors(EngEngine* e, EngMonitor* out, uint32_t* count) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkEngine(e); r != ENG_OK) return r;
        if (!count) return fail(ENG_ERROR_INVALID_ARGUMENT, "count is NULL");
        const std::vector<MonitorDesc> ms = e->plat ? e->plat->monitors() : std::vector<MonitorDesc>{};
        if (!out) { *count = (uint32_t)ms.size(); return ENG_OK; }
        if (*count < ms.size()) { *count = (uint32_t)ms.size(); return fail(ENG_ERROR_BUFFER_TOO_SMALL, "monitor array too small"); }
        for (size_t i = 0; i < ms.size(); ++i) out[i] = ms[i].id;
        *count = (uint32_t)ms.size();
        return ENG_OK;
    });
}

EngResult engGetMonitorInfo(EngEngine* e, EngMonitor monitor, EngMonitorInfo* out) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkEngine(e); r != ENG_OK) return r;
        if (!out) return fail(ENG_ERROR_INVALID_ARGUMENT, "out is NULL");
        if (badOut(out)) return ENG_ERROR_INVALID_ARGUMENT;
        for (const MonitorDesc& m : e->plat->monitors()) {
            if (m.id != monitor) continue;
            EngMonitorInfo i{};
            i.is_primary = m.primary ? ENG_TRUE : ENG_FALSE;
            i.x = m.x; i.y = m.y;
            i.width = (uint32_t)m.width; i.height = (uint32_t)m.height;
            i.content_scale = m.contentScale;
            i.hdr_headroom = 0.0f;   // unknown per monitor in this version
            i.current_mode.width_pixels  = (uint32_t)std::lround(m.currentMode.width * m.modePixelScale);
            i.current_mode.height_pixels = (uint32_t)std::lround(m.currentMode.height * m.modePixelScale);
            i.current_mode.refresh_millihertz = (uint32_t)m.currentMode.refreshMilliHz;
            std::snprintf(i.name, sizeof i.name, "%s", m.name.c_str());
            writeOut(out, i);
            return ENG_OK;
        }
        return fail(ENG_ERROR_NOT_FOUND, "no monitor " + std::to_string(monitor) + " (it may have been disconnected)");
    });
}

EngResult engGetMonitorModes(EngEngine* e, EngMonitor monitor, EngDisplayMode* out, uint32_t* count) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkEngine(e); r != ENG_OK) return r;
        if (!count) return fail(ENG_ERROR_INVALID_ARGUMENT, "count is NULL");
        const std::vector<DisplayModeDesc> ms = e->plat->monitorModes(monitor);
        if (ms.empty()) return fail(ENG_ERROR_NOT_FOUND, "no monitor " + std::to_string(monitor) + ", or it lists no modes");
        if (!out) { *count = (uint32_t)ms.size(); return ENG_OK; }
        if (*count < ms.size()) { *count = (uint32_t)ms.size(); return fail(ENG_ERROR_BUFFER_TOO_SMALL, "mode array too small"); }
        const float s = monitorScale(e, monitor);
        for (size_t i = 0; i < ms.size(); ++i) {
            out[i] = EngDisplayMode{};
            out[i].width_pixels  = (uint32_t)std::lround(ms[i].width * s);
            out[i].height_pixels = (uint32_t)std::lround(ms[i].height * s);
            out[i].refresh_millihertz = (uint32_t)ms[i].refreshMilliHz;
        }
        *count = (uint32_t)ms.size();
        return ENG_OK;
    });
}

// ── The window ─────────────────────────────────────────────────────────────

EngResult engCreateWindow(EngEngine* e, const EngWindowDesc* in, EngWindow* out) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkEngine(e); r != ENG_OK) return r;
        if (!out) return fail(ENG_ERROR_INVALID_ARGUMENT, "out is NULL");
        *out = 0;
        EngWindowDesc d;
        if (!readIn(in, d)) return fail(ENG_ERROR_INVALID_ARGUMENT, "desc is NULL or has no struct_size");
        if (EngResult r = frameIsYours(e, "engCreateWindow"); r != ENG_OK) return r;
        if (d.reserved) return fail(ENG_ERROR_INVALID_ARGUMENT, "reserved must be zero");
        if (EngResult r = engInternalCheckText(d.title, "title"); r != ENG_OK) return r;
        if (e->windowAlive || (e->started && !e->headless))
            return fail(ENG_ERROR_UNSUPPORTED, "this version has one window, and it exists (max_windows = 1)");
        if (e->started)
            return fail(ENG_ERROR_UNSUPPORTED, "the window must be created before the first engStep in this version "
                                               "(the engine started headless)");
        if (d.present_mode != ENG_PRESENT_VSYNC)
            return fail(ENG_ERROR_UNSUPPORTED, "only ENG_PRESENT_VSYNC is implemented in this version");
        if (d.max_frames_per_second)
            return fail(ENG_ERROR_UNSUPPORTED, "max_frames_per_second is not implemented yet (WO-061)");
        if (!e->plat || !e->plat->windowControl())
            return fail(ENG_ERROR_UNSUPPORTED, "this build's window backend has no window control");
        if (e->plat->monitors().empty())
            return fail(ENG_ERROR_UNSUPPORTED, "no display is available (max_windows = 0)");
        if (d.use_position && !e->plat->canPositionWindow())
            return fail(ENG_ERROR_UNSUPPORTED, "this platform does not let a window choose its position");

        if (EngResult r = start(e, &d); r != ENG_OK) return r;
        // Everything the platform applies after creation. A refusal tears the
        // window down again, so a failed create leaves no half-made window.
        EngResult r = ENG_OK;
        if (d.min_width || d.min_height || d.max_width || d.max_height)
            if (!e->plat->setWindowSizeLimits((int)d.min_width, (int)d.min_height, (int)d.max_width, (int)d.max_height))
                r = fail(ENG_ERROR_UNSUPPORTED, "size limits could not be applied");
        if (r == ENG_OK && d.aspect_numerator && d.aspect_denominator)
            if (!e->plat->setWindowAspect((int)d.aspect_numerator, (int)d.aspect_denominator))
                r = fail(ENG_ERROR_UNSUPPORTED, "the aspect ratio could not be applied");
        if (r == ENG_OK && d.use_position && !e->plat->setWindowPosition(d.x, d.y))
            r = fail(ENG_ERROR_UNSUPPORTED, "the position could not be applied");
        if (r == ENG_OK) r = applyFlags(e, d.flags);
        if (r == ENG_OK && (d.mode != ENG_WINDOW_MODE_WINDOWED || d.monitor))
            r = applyMode(e, d.mode, d.monitor, &d.exclusive_mode);
        if (r != ENG_OK) {
            const std::string why = t_lastError;
            e->rt->stopSimulation();
            e->rt->shutdown();
            e->rt.reset();
            e->started = false;
            e->windowAlive = false;
            e->platform = makeDefaultPlatform();
            e->plat = e->platform.get();
            return fail(r, why);
        }
        *out = e->windowHandle();
        return ENG_OK;
    });
}

EngResult engDestroyWindow(EngEngine* e, EngWindow w) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkWindow(e, w); r != ENG_OK) return r;
        // This version has one window: closing it ends the engine's run.
        e->windowAlive = false;
        e->quit = true;
        if (e->plat) e->plat->showWindow(false);
        return ENG_OK;
    });
}

EngResult engGetPrimaryWindow(EngEngine* e, EngWindow* out) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (out) *out = 0;
        if (EngResult r = checkEngine(e); r != ENG_OK) return r;
        if (!out) return fail(ENG_ERROR_INVALID_ARGUMENT, "out is NULL");
        if (!e->windowAlive)
            return fail(ENG_ERROR_NOT_FOUND, e->host ? "the window is the host's (the editor), not the game's" : "there is no window");
        *out = e->windowHandle();
        return ENG_OK;
    });
}

EngResult engGetProjectWindowDesc(EngEngine* e, EngWindowDesc* out) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkEngine(e); r != ENG_OK) return r;
        if (!out) return fail(ENG_ERROR_INVALID_ARGUMENT, "out is NULL");
        if (badOut(out)) return ENG_ERROR_INVALID_ARGUMENT;
        // The project the engine runs: the host's (a kit in the editor), the
        // started runtime's, or the one engCreateEngine named, read now.
        ProjectContext read;
        const ProjectContext* p = nullptr;
        if (e->host && e->host->hasProject()) p = &e->host->project();
        else if (e->rt && e->rt->hasProject()) p = &e->rt->project();
        else if (!e->projectPath.empty() && fs::exists(fs::path(e->projectPath) / "project.json")) {
            read = ProjectContext::load(e->projectPath);
            p = &read;
        }
        EngWindowDesc d{};
        if (p) {
            const ProjectContext::Window& w = p->window;
            using M = ProjectContext::Window::Mode;
            d.mode = w.mode == M::BorderlessFullscreen ? ENG_WINDOW_MODE_BORDERLESS_FULLSCREEN
                   : w.mode == M::ExclusiveFullscreen  ? ENG_WINDOW_MODE_EXCLUSIVE_FULLSCREEN
                                                       : ENG_WINDOW_MODE_WINDOWED;
            d.width = w.width;
            d.height = w.height;
            if (!w.resizable) d.flags |= ENG_WINDOW_FIXED_SIZE;
            if (!w.userModeChange) d.flags |= ENG_WINDOW_NO_USER_MODE_CHANGE;
            e->projectTitle = p->name;
            d.title = e->projectTitle.c_str();
        }
        writeOut(out, d);
        return ENG_OK;
    });
}

EngResult engSetPrimaryWindow(EngEngine* e, EngWindow w) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult { return checkWindow(e, w); });
}

EngResult engGetWindowInfo(EngEngine* e, EngWindow w, EngWindowInfo* out) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkWindow(e, w); r != ENG_OK) return r;
        if (!out) return fail(ENG_ERROR_INVALID_ARGUMENT, "out is NULL");
        if (badOut(out)) return ENG_ERROR_INVALID_ARGUMENT;
        WindowState s;
        if (!e->plat->windowState(s)) return fail(ENG_ERROR_UNSUPPORTED, "this platform cannot report the window's state");
        EngWindowInfo i{};
        i.mode = s.mode == WindowMode::BorderlessFullscreen ? ENG_WINDOW_MODE_BORDERLESS_FULLSCREEN
               : s.mode == WindowMode::ExclusiveFullscreen  ? ENG_WINDOW_MODE_EXCLUSIVE_FULLSCREEN
                                                            : ENG_WINDOW_MODE_WINDOWED;
        i.monitor = s.monitor;
        i.x = s.x; i.y = s.y;
        i.width = (uint32_t)s.width; i.height = (uint32_t)s.height;
        i.width_pixels = (uint32_t)s.widthPixels; i.height_pixels = (uint32_t)s.heightPixels;
        i.content_scale = s.contentScale;
        i.hdr_headroom = e->plat->hdrHeadroom();
        i.is_focused = s.focused; i.is_minimised = s.minimised; i.is_visible = s.visible;
        writeOut(out, i);
        return ENG_OK;
    });
}

EngResult engSetWindowMode(EngEngine* e, EngWindow w, EngWindowMode mode, EngMonitor monitor,
                           const EngDisplayMode* ex) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkWindow(e, w); r != ENG_OK) return r;
        return applyMode(e, mode, monitor, ex);
    });
}

EngResult engSetWindowTitle(EngEngine* e, EngWindow w, const char* title) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkWindow(e, w); r != ENG_OK) return r;
        if (!title) return fail(ENG_ERROR_INVALID_ARGUMENT, "title is NULL");
        if (EngResult r = engInternalCheckText(title, "title"); r != ENG_OK) return r;
        e->plat->setTitle(title);
        return ENG_OK;
    });
}

EngResult engSetWindowSize(EngEngine* e, EngWindow w, uint32_t width, uint32_t height) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkWindow(e, w); r != ENG_OK) return r;
        if (!width || !height) return fail(ENG_ERROR_INVALID_ARGUMENT, "width and height must be non-zero");
        if (!e->plat->setWindowSize((int)width, (int)height))
            return fail(ENG_ERROR_UNSUPPORTED, "the window could not be resized");
        return ENG_OK;
    });
}

EngResult engSetWindowPosition(EngEngine* e, EngWindow w, int32_t x, int32_t y) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkWindow(e, w); r != ENG_OK) return r;
        if (!e->plat->setWindowPosition(x, y))
            return fail(ENG_ERROR_UNSUPPORTED, "this platform does not let a window choose its position");
        return ENG_OK;
    });
}

EngResult engSetWindowSizeLimits(EngEngine* e, EngWindow w, uint32_t minW, uint32_t minH, uint32_t maxW,
                                 uint32_t maxH) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkWindow(e, w); r != ENG_OK) return r;
        if ((maxW && minW > maxW) || (maxH && minH > maxH))
            return fail(ENG_ERROR_INVALID_ARGUMENT, "a minimum is larger than its maximum");
        if (!e->plat->setWindowSizeLimits((int)minW, (int)minH, (int)maxW, (int)maxH))
            return fail(ENG_ERROR_UNSUPPORTED, "size limits could not be applied");
        return ENG_OK;
    });
}

EngResult engSetWindowAspect(EngEngine* e, EngWindow w, uint32_t numerator, uint32_t denominator) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkWindow(e, w); r != ENG_OK) return r;
        if ((numerator == 0) != (denominator == 0))
            return fail(ENG_ERROR_INVALID_ARGUMENT, "aspect: both zero (free) or both non-zero");
        if (!e->plat->setWindowAspect((int)numerator, (int)denominator))
            return fail(ENG_ERROR_UNSUPPORTED, "the aspect ratio could not be applied");
        return ENG_OK;
    });
}

EngResult engSetWindowFlags(EngEngine* e, EngWindow w, EngWindowFlags flags) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkWindow(e, w); r != ENG_OK) return r;
        const bool hiddenChanged = ((flags ^ e->windowFlags) & ENG_WINDOW_HIDDEN) != 0;
        if (EngResult r = applyFlags(e, flags); r != ENG_OK) return r;
        if (hiddenChanged) e->plat->showWindow((flags & ENG_WINDOW_HIDDEN) == 0);
        return ENG_OK;
    });
}

EngResult engShowWindow(EngEngine* e, EngWindow w, EngBool visible) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkWindow(e, w); r != ENG_OK) return r;
        if (!e->plat->showWindow(visible != 0)) return fail(ENG_ERROR_UNSUPPORTED, "the window could not be shown or hidden");
        if (visible) e->windowFlags &= ~(EngWindowFlags)ENG_WINDOW_HIDDEN;
        else         e->windowFlags |= ENG_WINDOW_HIDDEN;
        return ENG_OK;
    });
}

EngResult engFocusWindow(EngEngine* e, EngWindow w) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkWindow(e, w); r != ENG_OK) return r;
        if (!e->plat->focusWindow()) return fail(ENG_ERROR_UNSUPPORTED, "the window could not be focused");
        return ENG_OK;
    });
}

EngBool engNextEvent(EngEngine* e, EngEvent* out) {
    return guard<EngBool>(ENG_FALSE, [&]() -> EngBool {
        if (!out || checkEngine(e) != ENG_OK || badOut(out)) return ENG_FALSE;   // the event stays queued
        if (e->dropped) {   // the oldest news first: something was lost
            EngEvent ev = blankEvent(e, ENG_EVENT_OVERFLOWED, 0);
            ev.a = (int32_t)e->dropped;
            e->dropped = 0;
            writeOut(out, ev);
            return ENG_TRUE;
        }
        if (e->events.empty()) return ENG_FALSE;
        writeOut(out, e->events.front());
        e->events.pop_front();
        return ENG_TRUE;
    });
}

} // extern "C"

EngProc (*&engInternalExtraProcs())(const char*) {
    static EngProc (*fn)(const char*) = nullptr;
    return fn;
}

#include "capi/eng_internal.h"

void engInternalSetError(std::string message) { t_lastError = std::move(message); }
EngResult engInternalCheckText(const char* text, const char* what) {
    if (!text) return ENG_OK;
    const size_t bad = utf8::firstBad(text);
    if (bad == utf8::npos) return ENG_OK;
    char hex[8];
    std::snprintf(hex, sizeof hex, "0x%02X", (unsigned)(unsigned char)text[bad]);
    t_lastError = std::string(what) + " is not UTF-8: byte " + std::to_string(bad) + " (" + hex +
                  ") cannot be there (every string the engine takes is UTF-8, eng_base.h)";
    return ENG_ERROR_INVALID_ARGUMENT;
}
EngResult engInternalCheckEngine(const EngEngine* e) { return checkEngine(e); }
EngWorld*& engInternalWorldSlot(EngEngine* e) { return e->world; }

const EngRendererProvider* engInternalGameRenderer() {
#if ENGINE_PROVIDER_RENDERER_FORWARD_BGFX
    return engRendererForwardBgfxProvider();
#else
    return nullptr;
#endif
}

EngResult engInternalReadModule(const EngModuleDesc* in, const std::string& at, EngModuleDesc& d, std::string& why) {
    if (!readIn(in, d)) { why = at + " is NULL or has no struct_size"; return ENG_ERROR_INVALID_ARGUMENT; }
    if (!d.name || !*d.name) { why = at + " has no name"; return ENG_ERROR_INVALID_ARGUMENT; }
    for (auto [text, what] : {std::pair{d.name, ".name"}, std::pair{d.version, ".version"}})
        if (EngResult r = engInternalCheckText(text, (at + what).c_str()); r != ENG_OK) {
            why = engGetLastErrorMessage();
            return r;
        }
    const std::string who = "module '" + std::string(d.name) + "'" + (d.version ? std::string(" ") + d.version : "");
    if (const char* v = versionMismatch(d.api_version)) { why = who + ": " + v; return ENG_ERROR_ABI_MISMATCH; }
    if (d.reserved) { why = who + ": reserved must be zero"; return ENG_ERROR_INVALID_ARGUMENT; }
    if (d.requires_service_count) { why = who + " requires services, which are not in this version"; return ENG_ERROR_UNSUPPORTED; }
    if (d.reserved1) { why = who + ": reserved1 must be zero"; return ENG_ERROR_INVALID_ARGUMENT; }
    if (d.component_count > 1024) { why = who + ": component_count " + std::to_string(d.component_count) + " is over 1024"; return ENG_ERROR_INVALID_ARGUMENT; }
    if (d.component_count && !d.components) { why = who + ": component_count is " + std::to_string(d.component_count) + " and components is NULL"; return ENG_ERROR_INVALID_ARGUMENT; }
    for (uint32_t k = 0; k < d.component_count; ++k)
        if (!d.components[k]) { why = who + ": components[" + std::to_string(k) + "] is NULL"; return ENG_ERROR_INVALID_ARGUMENT; }
    return ENG_OK;
}

bool engInternalInModuleCall(EngEngine* e) { return e && e->inModuleCall; }

EngResult engInternalStartModules(EngEngine* e, EngWorld* w) {
    for (EngEngine::Module& m : e->modules) {
        // Its declared components first: on_world_start finds them by name.
        if (m.d.component_count) {
            t_lastError.clear();
            if (EngResult r = engInternalRegisterDeclared(*engInternalWorldFlecs(w), m.d); r != ENG_OK) {
                const std::string why = t_lastError;
                engInternalStopModules(e, w);
                return fail(r, why);
            }
        }
        if (m.d.on_world_start) {
            t_lastError.clear();
            e->inModuleCall = true;
            EngResult r = ENG_ERROR_INTERNAL;
            const size_t open = engInternalOpenIterations(w);
            m.worldState = nullptr;
            // What it creates is its own, as a project kit's is, and goes when
            // it stops: the world may outlive the program's handle while the
            // project's kits hold it (BUG-0159).
            const void* was = engInternalSetOwner(w, &m);
            const std::string threw = engInternalThrown([&] { r = m.d.on_world_start(w, m.state, &m.worldState); });
            engInternalSetOwner(w, was);
            e->inModuleCall = false;
            engInternalCloseIterations(w, open);
            if (!threw.empty()) { r = ENG_ERROR_INTERNAL; t_lastError = "it threw " + threw; }
            if (r != ENG_OK) {
                const std::string why = t_lastError;
                engInternalDropOwned(w, &m);   // made before it failed; it gets no on_world_stop
                engInternalStopModules(e, w);
                return fail(r, "module '" + m.name + "': on_world_start failed" + (why.empty() ? "" : ": " + why));
            }
        }
        m.worldStarted = true;
    }
    return ENG_OK;
}

void engInternalStopModules(EngEngine* e, EngWorld* w) {
    for (auto it = e->modules.rbegin(); it != e->modules.rend(); ++it) {
        if (!it->worldStarted) continue;
        it->worldStarted = false;
        if (it->d.on_world_stop) {
            e->inModuleCall = true;
            const size_t open = engInternalOpenIterations(w);
            const void* was = engInternalSetOwner(w, &*it);
            const std::string threw = engInternalThrown([&] { it->d.on_world_stop(w, it->state, it->worldState); });
            engInternalSetOwner(w, was);
            e->inModuleCall = false;
            engInternalCloseIterations(w, open);
            if (!threw.empty()) LOG_ERROR("Kit", "module '%s': on_world_stop threw %s", it->name.c_str(), threw.c_str());
        }
        // Its systems and queries end with it, even in a world that goes on
        // (shared with the project's kits): none runs with a world_state it let go.
        engInternalDropOwned(w, &*it);
    }
}

EngResult engInternalFrameIsYours(const EngEngine* e, const char* call) { return e ? frameIsYours(e, call) : ENG_OK; }

std::shared_ptr<EngEngine> engInternalMakeHostEngine(EngineRuntime* rt, std::function<void()> onQuit) {
    std::shared_ptr<EngEngine> e(new EngEngine());   // new, so its address is quarantined
    if (!e->registered) LOG_ERROR("Kit", "%u engines are in use: a kit's calls on its engine will be refused", englive::Registry::kMax);
    e->host = rt;
    e->plat = &rt->platform();
    e->onQuit = std::move(onQuit);
    e->headless = !e->plat->supportsRendering();
    return e;
}
void engInternalHostPlays(EngEngine* e) { if (e && e->host) e->quit = false; }

EngineRuntime* engInternalRuntime(EngEngine* e) {
    if (!e) return nullptr;
    if (e->host) return e->host;
    if (!e->started && start(e, nullptr) != ENG_OK) return nullptr;
    return e->rt.get();
}
