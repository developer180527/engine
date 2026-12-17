// ── eng_kits — a project's C modules, run as kits (WO-094) ───────────────────
// A C module named in project.json's "kits" is a shared library exporting
// engModuleEntry (eng_module.h). KitHost loads it like any kit; this file is
// what the C API gives it to run one: the entry is called with engGetProc,
// the description checked, on_load run, and the module wrapped as a plugin:
//
//   onAttach           its declared components, in the edited world
//   onSimulationStart  the simulation world's C world (shared by every C kit
//                      and the program's handle), its declared components,
//                      on_world_start; then the
//                      components it registered, in the edited world too
//                      (a snapshot Play's world is not the edited one)
//   onSimulationStop   on_world_stop, then whatever systems and queries the
//                      module made are destroyed, and the world let go
//   onDetach           on_unload
//
// A hot reload is a stop, a detach, a load and a start, so the new code
// starts in a world with none of the old code's systems in it.
#include <eng/engine.h>

#include "capi/eng_internal.h"
#include "core/logger.h"
#include "runtime/kit_host.h"
#include "runtime/plugin.h"
#include "runtime/runtime.h"
#include "runtime/runtime_context.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace {

class CModulePlugin final : public IEnginePlugin {
public:
    CModulePlugin(EngineRuntime* rt, std::shared_ptr<EngEngine> engine, const EngModuleDesc& d, void* state)
        : m_rt(rt), m_engine(std::move(engine)), m_d(d), m_name(d.name), m_version(d.version ? d.version : "?"), m_state(state) {}

    const char* name() const override { return m_name.c_str(); }
    const char* version() const override { return m_version.c_str(); }

    // Loaded with the project: its declared components go into the edited
    // world now, so a designer can add them before a first Play (eng_module.h).
    void onAttach(RuntimeContext& ctx) override {
        if (!m_d.component_count) return;
        if (engInternalRegisterDeclared(ctx.ecs, m_d) != ENG_OK)
            LOG_WARN("Kit", "%s (the edited world)", engGetLastErrorMessage());
    }
    void onDetach() override {
        if (!m_loaded) return;
        m_loaded = false;
        if (m_d.on_unload) {
            const std::string threw = engInternalThrown([&] { m_d.on_unload(m_engine.get(), m_state); });
            if (!threw.empty()) LOG_ERROR("Kit", "module '%s': on_unload threw %s", m_name.c_str(), threw.c_str());
        }
        // Only now: on_unload (a C++ kit's destructor) may end handles into
        // the worlds this kit saw. An ended world refuses them by name; it is
        // freed once no loaded kit can reach it.
        for (EngWorld* w : m_seen) engInternalForgetKitWorld(w);
        m_seen.clear();
    }
    void onSimulationStart(flecs::world& w) override {
        if (m_world) return;
        m_world = engInternalAcquireKitWorld(m_rt, w);
        engInternalSetWorldHost(m_world, m_engine.get());
        engInternalHostPlays(m_engine.get());
        m_worldState = nullptr;
        engInternalRetainKitWorld(m_world);
        m_seen.push_back(m_world);
        engInternalNameOwner(m_world, this, "kit '" + m_name + "'");   // a system of its that throws names it
        if (m_d.component_count && engInternalRegisterDeclared(w, m_d) != ENG_OK) {
            const std::string why = engGetLastErrorMessage();
            LOG_ERROR("Kit", "%s", why.c_str());
            m_rt->kits().startFailed(this, why);
            release();
            return;
        }
        if (!m_d.on_world_start) return;
        engInternalSetError("");
        const void* was = engInternalSetOwner(m_world, this);
        EngResult r = ENG_ERROR_INTERNAL;
        const size_t open = engInternalOpenIterations(m_world);
        const std::string threw = engInternalThrown([&] { r = m_d.on_world_start(m_world, m_state, &m_worldState); });
        engInternalSetOwner(m_world, was);
        engInternalCloseIterations(m_world, open);
        if (!threw.empty()) { r = ENG_ERROR_INTERNAL; engInternalSetError("it threw " + threw); }
        if (r == ENG_OK) {
            // A snapshot Play runs in a world of its own; the edited world gets
            // the kit's components too, as a C++ kit's onAttach gives it its own.
            engInternalMirrorComponents(w, m_rt->ctx().ecs);
            return;
        }
        // Nothing of it stays running: what it made is destroyed, its world
        // let go. The kit stays listed, and does nothing this session.
        // The last C API error is the reason only if a call failed; a kit's
        // own refusal sets none, so an empty one is said, not printed blank.
        const char* why = engGetLastErrorMessage();
        LOG_ERROR("Kit", "module '%s': on_world_start failed (%d): %s", m_name.c_str(), (int)r,
                  why && *why ? why : "the kit gave no reason through the C API");
        m_rt->kits().startFailed(this, std::string("on_world_start failed (") + std::to_string((int)r) + "): " +
                                           (why && *why ? why : "the kit gave no reason through the C API"));
        release();
    }
    void onSimulationStop() override {
        if (!m_world) return;
        if (m_d.on_world_stop) {
            const void* was = engInternalSetOwner(m_world, this);
            const size_t open = engInternalOpenIterations(m_world);
            const std::string threw = engInternalThrown([&] { m_d.on_world_stop(m_world, m_state, m_worldState); });
            engInternalSetOwner(m_world, was);
            engInternalCloseIterations(m_world, open);
            if (!threw.empty()) LOG_ERROR("Kit", "module '%s': on_world_stop threw %s", m_name.c_str(), threw.c_str());
        }
        release();
    }
    ~CModulePlugin() override { onSimulationStop(); onDetach(); }

private:
    void release() {
        engInternalDropOwned(m_world, this);
        engInternalReleaseKitWorld(m_world);
        m_world = nullptr;
        m_worldState = nullptr;
    }

    EngineRuntime* m_rt;
    std::shared_ptr<EngEngine> m_engine;   // the stand-in, or the program's (not owned)
    EngModuleDesc m_d;
    std::string m_name, m_version;
    void* m_state;
    void* m_worldState = nullptr;
    EngWorld* m_world = nullptr;
    std::vector<EngWorld*> m_seen;   // retained until on_unload has run
    bool m_loaded = true;
};

} // namespace

namespace {
// What a peek builds instead of a kit: nothing runs, nothing is attached.
class DeclarationsOnly final : public IEnginePlugin {
public:
    const char* name() const override { return "declarations"; }
    const char* version() const override { return ""; }
    void onAttach(RuntimeContext&) override {}
    void onDetach() override {}
    void onSimulationStart(flecs::world&) override {}
    void onSimulationStop() override {}
};
}  // namespace

// The editor edits before any Play, and a project's C kits load only at Play
// (and unload at Stop). Their declared components (EngModuleDesc.components)
// are data, so they are read now: each kit's library is loaded as Play would
// load it (a copy, never unmapped: module_loader.h), its description read
// and checked, the components registered in the edited world (everything is
// copied out of the library), and the library let go. No on_load, no
// on_world_start: none of the kit's own code runs but engModuleEntry.
static void declareKitComponents(EngineRuntime* rt) {
    if (!rt->hasProject()) return;
    flecs::world& edited = rt->ctx().ecs;
    const ProjectContext& project = rt->project();
    for (const ProjectContext::Kit& k : project.kits) {
        if (!k.enabled) continue;
        std::filesystem::path path(k.module);
        if (!path.is_absolute()) path = project.projectRoot / path;
        if (!std::filesystem::exists(path)) continue;   // Play says so, by name
        const modload::CModuleFactory peek = [&](void* entry, std::string& why) -> std::shared_ptr<IEnginePlugin> {
            const auto fn = reinterpret_cast<EngModuleEntryFn>(entry);
            const EngModuleDesc* desc = nullptr;
            if (const std::string threw = engInternalThrown([&] { desc = fn(&engGetProc); }); !threw.empty() || !desc) {
                why = "engModuleEntry gave no description";
                return nullptr;
            }
            EngModuleDesc d{};
            if (engInternalReadModule(desc, "its description", d, why) != ENG_OK) return nullptr;
            if (d.component_count && engInternalRegisterDeclared(edited, d) != ENG_OK)
                LOG_WARN("Kit", "%s (the edited world)", engGetLastErrorMessage());
            else if (d.component_count)
                LOG_INFO("Kit", "'%s': %u declared component(s) in the edited world", k.name.c_str(), d.component_count);
            return std::make_shared<DeclarationsOnly>();
        };
        modload::ModuleLibrary lib;
        lib.setCModules(&peek);
        if (lib.load(path, modload::ModuleLibrary::Reload::Allowed))
            lib.unload();   // the image is kept (never unmapped); only the stand-in goes
    }
}

void engInternalHostCModules(EngineRuntime* rt, EngEngine* program, std::function<void()> onQuit) {
    if (!rt) return;
    std::shared_ptr<EngEngine> engine = program ? std::shared_ptr<EngEngine>(program, [](EngEngine*) {})
                                                : engInternalMakeHostEngine(rt, std::move(onQuit));
    engInternalLuaEngine(rt, engine.get());   // scripts' eng window calls go to the same one
    rt->kits().setCModuleFactory([rt, engine](void* entry, std::string& why) -> std::shared_ptr<IEnginePlugin> {
        const auto fn = reinterpret_cast<EngModuleEntryFn>(entry);
        const EngModuleDesc* desc = nullptr;
        if (const std::string threw = engInternalThrown([&] { desc = fn(&engGetProc); }); !threw.empty()) {
            why = "engModuleEntry threw " + threw;
            return nullptr;
        }
        if (!desc) {
            why = "engModuleEntry returned NULL: the module refused to load";
            return nullptr;
        }
        EngModuleDesc d{};
        if (engInternalReadModule(desc, "its description", d, why) != ENG_OK) return nullptr;
        void* state = nullptr;
        if (d.on_load) {
            engInternalSetError("");
            EngResult r = ENG_ERROR_INTERNAL;
            const std::string threw = engInternalThrown([&] { r = d.on_load(engine.get(), &state); });
            if (!threw.empty()) { r = ENG_ERROR_INTERNAL; engInternalSetError("it threw " + threw); }
            if (r != ENG_OK) {
                why = "module '" + std::string(d.name) + "': on_load failed (" + std::to_string((int)r) +
                      "): " + engGetLastErrorMessage();
                return nullptr;
            }
        }
        return std::make_shared<CModulePlugin>(rt, engine, d, state);
    });
    declareKitComponents(rt);
}
