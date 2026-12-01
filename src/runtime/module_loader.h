#pragma once
// ── Module loader — shared dlopen plumbing for game modules & kits ───────────
// The low-level half of loading a hot-reloadable C++ module: copy-and-dlopen,
// resolve the ENGINE_GAME_MODULE exports, run the compatibility gauntlet, and
// wrap the C function table as an IEnginePlugin. Orchestration (when to load,
// how it joins a registry, reload policy) lives with each caller — engine_host
// for the dev runner, KitHost for project kits.
//
// A module compiles against engine headers but links NONE of the engine; every
// engine symbol (flecs, the C API, logger) resolves from the host executable
// at load time. The host must therefore export its symbols — ENABLE_EXPORTS on
// the engine_host / editor targets.
#include <engine/game_module.h>
#include <engine/contract.h>
#include <engine/engine_api_table.h>
#include "runtime/plugin.h"
#include "runtime/runtime_context.h"
#include "core/logger.h"

#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <map>
#include <string>
#include <vector>

#include "core/os_family.h"

#if defined(_WIN32)
// Guarded: the top-level CMakeLists already defines both for MSVC
// (add_compile_definitions), and an unguarded #define here is
// "warning C4005: macro redefinition" on every Windows TU that includes
// this. Harmless individually, and collectively it buries the warnings
// that mean something.
#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#  ifndef NOMINMAX
#    define NOMINMAX            // keep windows.h min/max macros out of bx/flecs/std
#  endif
#  include <windows.h>
#elif ENGINE_OS_POSIX
#  include <dlfcn.h>
#  include <unistd.h>   // getpid — temp module names are PID-unique (M.4)
#else
#  error "port: module loading needs a dynamic loader, or static module registration (WO-025)"
#endif

namespace modload {

namespace fs = std::filesystem;

// ── Dynamic-library shim ─────────────────────────────────────────────────────
// The only platform-specific surface: open a shared library, look up a symbol,
// close it, report the last error. POSIX dlfcn on macOS/Linux, the Win32 loader
// on Windows. Everything above this (gauntlet, adapter, watcher) is portable.
#if defined(_WIN32)
using LibHandle = HMODULE;
inline LibHandle libOpen(const fs::path& p) { return ::LoadLibraryW(p.c_str()); }
inline void*     libSym(LibHandle h, const char* n) { return (void*)::GetProcAddress(h, n); }
inline void      libClose(LibHandle h) { if (h) ::FreeLibrary(h); }
inline unsigned long osProcessId() { return (unsigned long)::GetCurrentProcessId(); }
inline std::string libError() {
    DWORD e = ::GetLastError();
    if (!e) return {};
    char* buf = nullptr;
    ::FormatMessageA(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                     FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, e, 0,
                     (char*)&buf, 0, nullptr);
    std::string s = buf ? buf : "unknown error";
    if (buf) ::LocalFree(buf);
    return s;
}
#elif ENGINE_OS_POSIX
using LibHandle = void*;
inline LibHandle libOpen(const fs::path& p) { return ::dlopen(p.c_str(), RTLD_NOW | RTLD_LOCAL); }
inline void*     libSym(LibHandle h, const char* n) { return ::dlsym(h, n); }
// DELIBERATELY UNUSED on both platforms — see unload(): retired images go to the
// graveyard and are never unmapped, because live worlds keep pointers into
// module code. Kept as the symmetric half of libOpen so the shim reads
// completely, and so the decision not to call it is visible here rather than
// only discoverable by grepping for callers.
inline void      libClose(LibHandle h) { if (h) ::dlclose(h); }
inline std::string libError() { const char* e = ::dlerror(); return e ? e : ""; }
inline unsigned long osProcessId() { return (unsigned long)::getpid(); }
#else
#  error "port: module loading needs libOpen/libSym/libClose/libError and a process id"
#endif

// ── Host-side adapter ────────────────────────────────────────────────────────
// Wraps the module's C function table as an IEnginePlugin for the registry.
// This object is HOST code — only the table's function pointers reach into the
// module, and every call null-checks. No C++ type crosses the boundary.
class GameModuleAdapter final : public IEnginePlugin {
public:
    explicit GameModuleAdapter(EngineGameModuleV1* t) : m_t(t) {}

    const char* name()    const override { return m_t->name    ? m_t->name    : "module"; }
    const char* version() const override { return m_t->version ? m_t->version : "?"; }

    void onAttach(RuntimeContext& c) override { if (m_t->attach) m_t->attach(m_t->user, &c); }
    void onDetach()                  override { if (m_t->detach) m_t->detach(m_t->user); }
    void onSimulationStart(flecs::world& w) override {
        if (m_t->simStart) m_t->simStart(m_t->user, w.c_ptr());
    }
    void onSimulationStop() override { if (m_t->simStop) m_t->simStop(m_t->user); }
    void onUpdate(flecs::world& w, float dt) override {
        if (m_t->update) m_t->update(m_t->user, w.c_ptr(), dt);
    }
    void onFrame(flecs::world& w, float dt) override {
        if (m_t->frame) m_t->frame(m_t->user, w.c_ptr(), dt);
    }
    void onPhysicsStep(flecs::world& w, float dt) override {
        if (m_t->physicsStep) m_t->physicsStep(m_t->user, w.c_ptr(), dt);
    }
    void onPostPhysics(flecs::world& w) override {
        if (m_t->postPhysics) m_t->postPhysics(m_t->user, w.c_ptr());
    }
    void onEditorUI() override { if (m_t->editorUi) m_t->editorUi(m_t->user); }

private:
    EngineGameModuleV1* m_t;
};

// ── Module library ───────────────────────────────────────────────────────────
// One loaded shared module: the dlopen handle, the module-owned table, and the
// host-side adapter plugin. dlopen caches by path/inode, so we load a COPY —
// that sidesteps staleness and lets the build relink the original while the old
// code still runs. unload() must destroy the table (module-side) strictly
// before dlclose.
// ── Contract registry — cross-module component-contract gauntlet ────────────
// First declaration of a contract pins {version, layout}; every later module
// must match or is refused (see engine/contract.h). Refcounted: when the last
// module holding a pin unloads, the pin retires — so a hot-reloaded kit with
// an intentionally NEW contract version loads cleanly once its old image and
// all peers are gone.
struct ContractPin { uint32_t version; uint64_t layout; int refs; };
inline std::map<std::string, ContractPin>& contractRegistry() {
    static std::map<std::string, ContractPin> r;
    return r;
}

// ── C modules (eng_module.h, WO-094) ─────────────────────────────────────────
// A library exporting engModuleEntry is a C module: no C++ table, no ABI
// fingerprint, nothing of the engine's linked. The runtime cannot run one
// itself (src/capi depends on src/runtime, not the other way), so the C API
// installs this on a host (engInternalHostCModules). It builds the plugin
// from the entry, or says why not.
using CModuleFactory = std::function<std::shared_ptr<IEnginePlugin>(void* entry, std::string& why)>;

class ModuleLibrary {
public:
    // The host's C module factory, or null: a C module is then refused by name.
    void setCModules(const CModuleFactory* f) { m_cModules = f; }
    ModuleLibrary() = default;
    ~ModuleLibrary() { unload(); }
    void releaseContracts() {
        for (const std::string& name : m_contracts) {
            auto it = contractRegistry().find(name);
            if (it != contractRegistry().end() && --it->second.refs <= 0)
                contractRegistry().erase(it);
        }
        m_contracts.clear();
    }
    ModuleLibrary(const ModuleLibrary&)            = delete;
    ModuleLibrary& operator=(const ModuleLibrary&) = delete;

    // ── Why there are two ways to load ──────────────────────────────────────
    // COPY exists for hot-reload and nothing else: dlopen caches by inode, and a
    // rebuild has to be able to overwrite the file on disk while the previous
    // image is still mapped. A host that never reloads gains nothing from it and
    // pays for it three times over — a full copy of every kit binary at startup,
    // a temp file per kit left behind on exit, and, on Windows, a mapped DLL that
    // cannot be deleted.
    //
    // That cost was being paid in SHIPPED GAMES. `engine_build` assembles
    // `dist/kits/` out of real kit binaries and rewrites project.json to point at
    // them, so `engine_player` goes down this path like the editor does — while
    // the comment on unload() claimed "shipped games statically link kits and
    // never come here". They do come here, and they do not reload.
    enum class Reload { Allowed, Never };

    bool load(const fs::path& sourcePath, Reload reload = Reload::Allowed) {
        std::error_code ec;
        if (reload == Reload::Never) {
            // In place. Nothing to clean up afterwards, and startup does not read
            // and rewrite every kit binary for a capability this host has no way
            // to use.
            m_handle = libOpen(sourcePath);
            if (!m_handle) {
                LOG_ERROR("Module", "load failed: %s", libError().c_str());
                return false;
            }
            return finishLoad(sourcePath);
        }
        // PID in the name: the per-process counter alone collides across
        // concurrent engine instances (two editors, a CI matrix) sharing the
        // system temp dir — one process's copy_file racing another's libOpen
        // on the identical path (audit M.4).
        m_tempPath = fs::temp_directory_path()
                   / ("engine_module_" + std::to_string(osProcessId()) + "_"
                      + std::to_string(nextTempId())
                      + sourcePath.extension().string());
        fs::copy_file(sourcePath, m_tempPath,
                      fs::copy_options::overwrite_existing, ec);
        if (ec) {
            LOG_ERROR("Module", "Copy failed: %s (%s)",
                      sourcePath.string().c_str(), ec.message().c_str());
            return false;
        }

        m_handle = libOpen(m_tempPath);
        if (!m_handle) {
            LOG_ERROR("Module", "load failed: %s", libError().c_str());
            return false;
        }
        return finishLoad(sourcePath);
    }

    // The half that is identical whether the image came from a temp copy or from
    // the file itself: resolve the exports, run the compatibility gauntlet, pin
    // the component contracts, build the adapter.
private:
    // "CollisionEvents (kit revision 0, engine revision 1), ..." for every
    // component whose revision the loaded image disagrees with; empty if none.
    // One entry per component whose meaning the kit was built against an
    // older revision of: "Name (kit revision k, engine revision e)".
    std::vector<std::string> changedComponentMeanings() const {
        const EngineComponentRevision* rows = nullptr;
        int n = 0;
        if (auto fn = (EngineModuleComponentRevisionsV1Fn)
                libSym(m_handle, "engineModuleComponentRevisionsV1"))
            rows = fn(&n);
        std::vector<std::string> out;
        for (const EngineComponentRevision& host : engine_abi::kComponentRevisions) {
            uint32_t kit = 0;
            for (int i = 0; rows && i < n; ++i)
                if (rows[i].name && std::string(rows[i].name) == host.name) kit = rows[i].revision;
            if (kit == host.revision) continue;
            out.push_back(std::string(host.name) + " (kit revision " + std::to_string(kit) +
                          ", engine revision " + std::to_string(host.revision) + ")");
        }
        return out;
    }

    bool finishLoad(const fs::path& sourcePath) {
        (void)sourcePath;
        if (void* entry = libSym(m_handle, "engModuleEntry")) {
            if (!m_cModules || !*m_cModules) {
                LOG_ERROR("Module", "%s is a C module (engModuleEntry), and this host "
                          "cannot run C modules (it was built without the C API)",
                          sourcePath.string().c_str());
                unload();
                return false;
            }
            std::string why;
            m_plugin = (*m_cModules)(entry, why);
            if (!m_plugin) {
                LOG_ERROR("Module", "C module %s refused: %s", sourcePath.string().c_str(), why.c_str());
                unload();
                return false;
            }
            return true;
        }
        auto create  = (EngineGameModuleCreateV1Fn) libSym(m_handle, "engineGameModuleCreateV1");
        auto destroy = (EngineGameModuleDestroyV1Fn)libSym(m_handle, "engineGameModuleDestroyV1");
        if (!create || !destroy) {
            LOG_ERROR("Module", "Missing ENGINE_GAME_MODULE exports "
                      "(engineGameModuleCreateV1/DestroyV1)");
            unload();
            return false;
        }

        EngineGameModuleV1* t = create();
        if (!t) {
            LOG_ERROR("Module", "engineGameModuleCreateV1 returned null");
            unload();
            return false;
        }
        auto refuse = [&]() { destroy(t); unload(); return false; };

        // ── Compatibility gauntlet ──────────────────────────────────────────
        if (t->structSize != sizeof(EngineGameModuleV1)) {
            LOG_ERROR("Module", "Table size %u != host %zu — SDK mismatch, "
                      "rebuild the module", t->structSize,
                      sizeof(EngineGameModuleV1));
            return refuse();
        }
        if (t->apiVersion != ENGINE_GAME_API_VERSION) {
            LOG_ERROR("Module", "API version %u != host %d — rebuild against "
                      "the current SDK", t->apiVersion, ENGINE_GAME_API_VERSION);
            return refuse();
        }
        // Compiler + C++ standard + build mode must match exactly — a debug
        // module against a release host corrupts memory in ways no version int
        // catches.
        if (!t->abiFingerprint ||
            std::string(t->abiFingerprint) != ENGINE_ABI_FINGERPRINT) {
            LOG_ERROR("Module", "ABI mismatch:\n  host:   %s\n  module: %s",
                      ENGINE_ABI_FINGERPRINT,
                      t->abiFingerprint ? t->abiFingerprint : "(null)");
            return refuse();
        }
        // World data SURVIVES reloads; a module built against changed component
        // layouts would misread live ECS memory. Refuse, restart.
        if (t->componentLayoutHash != engine_abi::componentLayoutHash()) {
            // A changed MEANING is named, with where to read what changed
            // (WO-051). A module with no revisions export predates them: every
            // component it saw was revision 0.
            //
            // One line per component, and the guide on a line of its own: a
            // log message holds 192 bytes (core/logger.h), and with two
            // components on one line the guide's path was cut off mid-word.
            const std::vector<std::string> changed = changedComponentMeanings();
            if (!changed.empty()) {
                for (const std::string& c : changed)
                    LOG_ERROR("Module", "Built against an older meaning of %s", c.c_str());
                LOG_ERROR("Module", "Rebuild the kit; what changed in each, and what to do: "
                          "docs/guides/kit-abi-revisions.md");
                return refuse();
            }
            LOG_ERROR("Module", "Component layout changed since the host was "
                      "built — RESTART the host (live world data would be "
                      "misread by the new module)");
            return refuse();
        }
        // EXPLICIT API HANDOFF: modules built with engine_api_client.h get
        // the versioned function table instead of dynamic-lookup symbols
        // (per-subsystem versions checked module-side; see engine_api_table.h).
        // Optional symbol — older modules keep resolving dynamically.
        // libSym, not raw dlsym: dlsym is POSIX-only and this file's own
        // portable wrapper exists precisely for this call (audit H.3).
        if (auto bindApi = (EngineModuleBindApiV1Fn)
                libSym(m_handle, "engineModuleBindApiV1"))
            bindApi(engineApiHostTable());

        // Kit-to-kit CONTRACTS (shared component headers): flecs matches them
        // across modules by NAME, so version/layout skew between two kits is
        // silent memory corruption. Modules export their view (optional
        // symbol); mismatches against the pinned registry are refused.
        if (auto contractsFn = (EngineModuleContractsV1Fn)
                libSym(m_handle, "engineModuleContractsV1")) {
            int n = 0;
            const EngineContractDecl* decls = contractsFn(&n);
            for (int i = 0; i < n; ++i) {
                auto it = contractRegistry().find(decls[i].name);
                if (it == contractRegistry().end()) continue;
                if (it->second.version != decls[i].version ||
                    it->second.layout  != decls[i].layout) {
                    LOG_ERROR("Module", "contract '%s' mismatch: this module "
                              "declares v%u/0x%llx, loaded modules pinned "
                              "v%u/0x%llx — rebuild the older side",
                              decls[i].name, decls[i].version,
                              (unsigned long long)decls[i].layout,
                              it->second.version,
                              (unsigned long long)it->second.layout);
                    return refuse();
                }
            }
            for (int i = 0; i < n; ++i) {   // all compatible — take refs
                auto& pin = contractRegistry()[decls[i].name];
                if (pin.refs == 0) { pin.version = decls[i].version;
                                     pin.layout  = decls[i].layout; }
                ++pin.refs;
                m_contracts.push_back(decls[i].name);
            }
        }

        if (t->loadReason)
            t->loadReason(t->user, m_loadCount++ == 0
                          ? ENGINE_MODULE_LOAD_INITIAL
                          : ENGINE_MODULE_LOAD_HOTRELOAD);

        m_table   = t;
        m_destroy = destroy;
        m_plugin  = std::make_shared<GameModuleAdapter>(t); // host-side object
        return true;
    }

    // Retire the module: destroy its instance + table (module-side) so its
    // code stops RUNNING — but the image is NEVER unmapped. Live worlds keep
    // pointers into module code long after the plugin is gone: flecs component
    // hooks (ctor/dtor/move template instantiations of every component the
    // module registered) stay in the world's type records, and other kits keep
    // adding those components through the shared contract. dlclosing here made
    // "unload kit mid-play, resume, shoot" jump into unmapped memory. Retired
    // handles are parked in a process-lifetime graveyard instead — the Unreal
    // hot-reload model.
    //
    // COST, stated correctly. An earlier version of this comment said "shipped
    // games statically link kits and never come here", and that is false:
    // `engine_build` assembles dist/kits/ from real kit binaries and rewrites
    // project.json to point at them, so `engine_player` loads them exactly like
    // the editor does. What IS true is that a shipped player calls
    // startSimulation/stopSimulation once each, so the graveyard holds one entry
    // per kit and is bounded by the kit count — it cannot grow during play unless
    // the game itself calls kitLoad/kitUnload. The unbounded case is the editor,
    // where it is one small mapped image per reload and that is the trade.
    // Reload::Never (see load()) is what removes the other two costs — the
    // startup copy and the temp-file litter — for hosts that cannot reload.
    // Safe to call repeatedly. The caller MUST have already released every
    // shared_ptr to plugin() — the adapter's deleter lives in the host, but the
    // table it points at dies here.
public:
    void unload() {
        releaseContracts();
        // ── The one retention contract still enforced only by comment ────────
        // The graveyard means CODE and STRING LITERALS from this image are safe
        // to hold forever. The TABLE is not: m_destroy below is the module's own
        // delete, so any adapter still referencing it becomes a live shared_ptr
        // into freed module memory. `plugin()` hands out shared_ptrs, and the
        // rule "release them all first" was a sentence in a comment. Checked
        // now — use_count() of 1 is our own m_plugin.
        if (m_plugin && m_plugin.use_count() > 1)
            LOG_ERROR("Module", "unload() with %ld outstanding plugin() "
                      "reference(s) — the adapter's table is about to be "
                      "destroyed and those holders will dereference freed module "
                      "memory. Unregister the plugin before unloading.",
                      (long)m_plugin.use_count() - 1);
        if (m_table && m_destroy) m_destroy(m_table);  // module-side delete
        m_table   = nullptr;
        m_destroy = nullptr;
        // Audit C.2: drop our adapter reference too. The adapter's raw table
        // pointer just died above; on a successful reload load() overwrites
        // m_plugin anyway, but after a FAILED reload the old code left a
        // stale adapter here — any future plugin() caller would get a live
        // shared_ptr into freed module memory. plugin() must never return
        // an adapter whose table is known-destroyed.
        m_plugin.reset();
        if (m_handle) { graveyard().push_back(m_handle); m_handle = nullptr; }
        // The temp copy stays on disk while the image is mapped (Windows can't
        // delete a loaded DLL; keep POSIX uniform). The OS temp cleaner owns it.
        m_tempPath.clear();
    }

    // Images retired by unload(); mapped until process exit — never dlclose.
    static std::vector<LibHandle>& graveyard() {
        static std::vector<LibHandle> g;
        return g;
    }

    std::shared_ptr<IEnginePlugin> plugin() const { return m_plugin; }
    bool loaded() const { return m_handle != nullptr; }

private:
    static unsigned nextTempId() {
        static std::atomic<unsigned> s_counter{0};
        return s_counter.fetch_add(1);
    }

    LibHandle                      m_handle  = nullptr;
    std::vector<std::string>       m_contracts;   // pins held by this image
    std::shared_ptr<IEnginePlugin> m_plugin;            // host-side adapter
    EngineGameModuleV1*            m_table   = nullptr; // module-owned
    EngineGameModuleDestroyV1Fn    m_destroy = nullptr;
    fs::path                       m_tempPath;
    const CModuleFactory*          m_cModules = nullptr;
    int                            m_loadCount = 0;
};

// ── Module watcher ───────────────────────────────────────────────────────────
// Watches a module file; reports a change only once the mtime has been stable
// for a couple of polls (the linker may still be writing).
class ModuleWatcher {
public:
    explicit ModuleWatcher(const fs::path& path) : m_path(path) {
        m_lastSeen = mtime();
    }
    bool changed(float dt) {
        m_sinceCheck += dt;
        if (m_sinceCheck < 0.25f) return false;
        m_sinceCheck = 0.0f;

        auto t = mtime();
        if (t != m_lastSeen) {
            m_hasPending  = true;
            m_stablePolls = 0;
            m_lastSeen    = t;
            return false;
        }
        if (m_hasPending && ++m_stablePolls >= 2) {
            m_hasPending = false;
            return true;
        }
        return false;
    }
private:
    fs::file_time_type mtime() const {
        std::error_code ec;
        auto t = fs::last_write_time(m_path, ec);
        return ec ? fs::file_time_type{} : t;
    }
    fs::path           m_path;
    fs::file_time_type m_lastSeen{};
    bool               m_hasPending  = false;
    int                m_stablePolls = 0;
    float              m_sinceCheck  = 0.0f;
};

} // namespace modload
