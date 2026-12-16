#pragma once
#include "runtime/plugin.h"
#include "core/content/content_mount.h"
#include "core/logger.h"
#include "runtime/provider_registry.h"  // ProviderContext: what this provider is given (WO-087)
#include "runtime/runtime_context.h"   // only for the SDK's direct form, below
#include "runtime/scripting/script_host.h"
#include "runtime/scripting/script_watchdog.h"
#include "components/script_component.h"
#include "components/contact_stream.h"
#include "core/memory/mem.h"
#include <lua.hpp>
#include <filesystem>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <string>

// ── LuaScriptPlugin ────────────────────────────────────────────────────────
// Lua 5.4 backend with per-entity script lifecycle.
//
// Script file convention — returns a table of methods (a "behavior"):
//   local M = {}
//   function M:onStart()        self.speed = 5 end
//   function M:onUpdate(dt)     ... eng.getComponent(self.entity, "core.Transform") ... end
//   function M:onDestroy()      ... end
//   return M
//
// Each entity with a ScriptComponent gets an instance table (state lives on
// self; self.entity is its EngEntity, an integer). What a script calls is
// `eng`, the C API (src/capi/eng_lua.cpp), installed through the host's
// ScriptHost::LuaLibrary. Every Play has a Lua state of its own: nothing a
// script kept, a global or an entity handle, outlives the Play it was made in.
class LuaScriptPlugin final : public IEnginePlugin {
public:
    const char* name()    const override { return "Scripting"; }
    const char* version() const override { return "5.4-lua"; }

    // Everything it needs, given once (WO-087): the project's roots and the
    // runtime's ScriptHost, which it is the Lua frontend over. It reads nothing
    // else of the runtime's.
    explicit LuaScriptPlugin(const providers::ProviderContext& c)
        : m_host(c.scriptHost), m_projectRoot(c.projectRoot), m_assetsRoot(c.assetsRoot), m_given(true) {}
    // The SDK's documented direct form (include/engine/plugins.h, frozen):
    // made with nothing, it takes the same three things from the context it is
    // attached with, as it always has.
    LuaScriptPlugin() = default;

    void onAttach(RuntimeContext& ec) override {
        if (!m_given) {
            m_projectRoot = ec.project.projectRoot;
            m_assetsRoot  = ec.project.assetsRoot;
            m_host        = ec.scriptHost;
        }
        if (!m_host) { LOG_ERROR("Script", "the scripting provider was created with no ScriptHost"); return; }
        m_host->setFileRoots(m_projectRoot, m_assetsRoot);   // what scripts may open
        m_host->setStartScripts([this](flecs::world& w) { startScripts(w); });
        LOG_SUCCESS("Script", "%s online%s", LUA_RELEASE,
                    m_host->luaLibrary().install ? "" : " — with no `eng`: this host did not give scripts the C API (engInternalHostLua)");
    }

    void onDetach() override {
        endScriptStream();   // detached mid-Play: its observer calls into this plugin
        if (m_host) m_host->setStartScripts(nullptr);
        closeState();
    }

    // Opened at Play with the session's seed, closed at Stop: every Play starts
    // from nothing a script kept, and a host that is not playing holds no state.
    // A Lua state, with the safe libraries and `eng`, and what all scripts
    // share locked.
    bool openState() {
        // Lua allocates EVERYTHING through one realloc-style callback — the
        // cleanest hook of the third parties. Scripting heap.
        m_L = lua_newstate(
            [](void*, void* p, size_t, size_t nsize) -> void* {
                if (nsize == 0) { mem::free(p); return nullptr; }
                if (!p) return mem::alloc(nsize, 16, mem::Tag::Scripting);
                return mem::realloc(p, nsize);
            },
            nullptr, (lua_Unsigned)m_host->simSeed());
        if (!m_L) { LOG_ERROR("Script", "Failed to create Lua state"); return false; }
        // Found again from any coroutine: Lua copies this pointer to each.
        *static_cast<ScriptWatchdog**>(lua_getextraspace(m_L)) = &m_watchdog;
        lua_setinterrupthandler(onInterrupt);
        lua_atpanic(m_L, [](lua_State* L) -> int {
            LOG_ERROR("Script", "Lua panic: %s", lua_tostring(L, -1));
            return 0;   // Lua abort()s after this returns
        });
        openSafeLibs(m_L);
        m_host->installLuaLibrary(m_L);   // `eng`, the C API, when the host gives it
        lockShared(m_L);
        return true;
    }
    void closeState() {
        ScriptWatchdog::Guard guard(m_watchdog, timeLimit());   // finalizers are script code
        clearInstances(); clearModules();
        if (m_L) { lua_close(m_L); m_L = nullptr; }
    }

    void onSimulationStart(flecs::world& gw) override {
        if (!m_host) return;
        closeState();
        if (!openState()) return;
        // World binding, session epoch and frame state are runtime-owned now
        // (EngineRuntime::startSimulation / tickSimulation) — the host is
        // already bound to gw when this broadcast arrives.
        bindPhysics(gw);         // grab the physics service if it is already up
        bindAudio(gw);           // and the audio service
    }

    // Called by the runtime once every plugin and kit has started
    // (ScriptHost::startScripts), so onStart can use a kit's components.
    void startScripts(flecs::world& gw) {
        if (!m_L) return;
        // Collect first (don't instantiate inside the query — onStart may
        // make structural changes). Then instantiate inside a defer scope.
        std::vector<Init> toInit;
        gw.query_builder<ScriptComponent>().build()
            .each([&](flecs::entity e, ScriptComponent& sc) {
                if (!sc.scriptPath.empty()) toInit.push_back({e, sc.scriptPath});
            });

        // Autorun: scan scripts/autorun/ and create headless entities for each
        // .lua file found. These participate in the full lifecycle (onStart,
        // onUpdate, onDestroy) but don't require manual entity creation.
        // Ideal for test scripts, global systems, and one-shot setup code.
        collectAutorunScripts(gw, toInit);

        gw.defer_begin();
        for (auto& i : toInit) instantiate(i.e, i.path);
        endScope(gw);
        LOG_INFO("Script", "Play: %zu script instance(s) (%zu autorun)",
                 m_instances.size(), m_autorunEntities.size());
        // Scripts given later (a template spawned, an entity cloned, one set
        // by a kit) start, and removed ones end: an observer notes which
        // entity, and the next update looks at what it holds then. An
        // observer, not a change stream: a game with no such event pays
        // nothing, and an empty game keeps no stream (empty_game_budget_test).
        m_scriptEvents.clear();
        m_scriptObserver = gw.observer<const ScriptComponent>("LuaScripts.given")
            .event(flecs::OnAdd).event(flecs::OnSet).event(flecs::OnRemove)
            .each([this](flecs::iter& it, size_t row, const ScriptComponent&) {
                m_scriptEvents.push_back(it.entity(row).id());
            });
        m_observedWorld = gw.c_ptr();
    }

    void onSimulationStop() override {
        if (!m_host) return;
        endScriptStream();
        for (auto& inst : m_instances)
            if (!inst.errored) dispatch(inst, "onDestroy", false, 0.0f);
        clearInstances();
        clearModules();          // next Play reloads scripts from disk
        // Destroy autorun entities — they were created by us, not the scene
        for (auto eid : m_autorunEntities) {
            flecs::entity e = m_host->world()->entity(eid);
            if (e.is_alive()) e.destruct();
        }
        m_autorunEntities.clear();
        m_host->stopLuaLibrary();   // what `eng` took of this world is let go
        closeState();
        // World/services unbind runtime-side after this broadcast completes.
    }

    void onUpdate(flecs::world& gw, float dt) override {
        if (!m_L || !m_host) return;

        // Live script reload: if any loaded .lua changed on disk, rebuild
        // every instance from fresh sources (script state resets; entities
        // and the world are untouched).
        m_reloadTimer += dt;
        if (m_reloadTimer >= 0.75f) {
            m_reloadTimer = 0.0f;
            if (anyScriptChanged()) reloadScripts(gw);
        }

        gw.defer_begin();        // defer spawn/destroy issued from scripts
        adoptScripts(gw);        // before the loop: it grows and shrinks m_instances
        for (auto& inst : m_instances) {
            if (inst.errored) continue;
            if (!gw.entity(inst.id).is_alive()) continue;
            dispatch(inst, "onUpdate", true, dt);
        }
        endScope(gw);
    }

    // Post-physics: deliver this step's contacts to scripts as
    // onCollisionEnter(other) / onCollisionExit(other), in the contact
    // stream's order (WO-052): by entity, then step, ends before begins.
    // Physics::onPostPhysics (registered first) wrote the stream just before
    // this runs. No query: a quiet step is an empty stream, and costs nothing.
    void onPostPhysics(flecs::world& gw) override {
        if (!m_L || m_instances.empty()) return;
        const ContactStream* stream = gw.try_get<ContactStream>();
        if (!stream || stream->records.empty()) return;
        gw.defer_begin();   // handlers may spawn/destroy
        for (const EngContact& r : stream->records) {
            // Looked up per record: a handler that spawns a scripted entity
            // may grow m_instances, so no pointer is held across a dispatch.
            Instance* inst = findInstance(r.self);
            if (!inst || inst->errored) continue;
            dispatchEntity(*inst, r.kind == ENG_CONTACT_BEGAN ? "onCollisionEnter" : "onCollisionExit", r.other);
        }
        endScope(gw);
    }

    // ── Stats (UI-free — the editor's Plugins panel reads these) ────────
    bool vmRunning()     const { return m_L != nullptr; }
    int  instanceCount() const { return (int)m_instances.size(); }

private:
    struct Init { flecs::entity e; std::string path; };
    struct Instance { flecs::entity_t id; int ref; int moduleRef; bool errored = false; std::string path; };

    double timeLimit() const { return m_host ? m_host->timeLimit() : 0.0; }

    // Lua calls this from a script that is running while an interrupt is
    // wanted. Every later check raises again until the call is over, so a
    // script cannot catch it and go on.
    static void onInterrupt(lua_State* L) {
        ScriptWatchdog* w = *static_cast<ScriptWatchdog**>(lua_getextraspace(L));
        if (!w || !w->expired()) return;   // another runtime's script
        w->noteStopped();
        if (!lua_checkstack(L, LUA_MINSTACK)) { lua_pushnil(L); lua_error(L); }
        luaL_where(L, 0);                  // "" in a C function: its caller then
        if (!*lua_tostring(L, -1)) { lua_pop(L, 1); luaL_where(L, 1); }
        lua_pushfstring(L, "stopped: it ran longer than %f s (scripting.timeLimitSeconds in project.json)", (lua_Number)w->limit());
        lua_concat(L, 2);
        lua_error(L);
    }
    // One script on many entities is stopped once, not once for each.
    void stopModule(int moduleRef) {
        for (auto& inst : m_instances) if (inst.moduleRef == moduleRef) inst.errored = true;
        // order-free: fills a set that is only looked up.
        for (auto& kv : m_moduleRefs)  if (kv.second == moduleRef) m_stoppedPaths.insert(kv.first);
    }

    // Ends a script scope's deferral (ScriptHost::endScriptScope).
    void endScope(flecs::world& gw) {
        if (m_host) m_host->endScriptScope(gw);
        else gw.defer_end();
    }

    // setmetatable without finalizers. Lua runs them whenever it collects, in
    // the middle of whichever script is running, so one that loops for ever
    // stopped an innocent script (WO-108).
    static int setMetatable(lua_State* L) {
        if (lua_istable(L, 2)) {
            lua_pushliteral(L, "__gc");
            if (lua_rawget(L, 2) != LUA_TNIL) return luaL_error(L, "__gc (a finalizer) is not available to scripts");
            lua_pop(L, 1);
        }
        lua_pushvalue(L, lua_upvalueindex(1));
        lua_insert(L, 1);
        lua_call(L, lua_gettop(L) - 1, 1);
        return 1;
    }

    // Sandbox: open only base/table/string/math/coroutine. io/os/package/
    // debug are never opened; strip code-loading base globals.
    static void openSafeLibs(lua_State* L) {
        luaL_requiref(L, LUA_GNAME,       luaopen_base,      1); lua_pop(L, 1);
        luaL_requiref(L, LUA_TABLIBNAME,  luaopen_table,     1); lua_pop(L, 1);
        luaL_requiref(L, LUA_STRLIBNAME,  luaopen_string,    1); lua_pop(L, 1);
        luaL_requiref(L, LUA_MATHLIBNAME, luaopen_math,      1); lua_pop(L, 1);
        luaL_requiref(L, LUA_COLIBNAME,   luaopen_coroutine, 1); lua_pop(L, 1);
        lua_getglobal(L, "setmetatable");
        lua_pushcclosure(L, setMetatable, 1);
        lua_setglobal(L, "setmetatable");
        static const char* kStrip[] = {"dofile","loadfile","load","require","collectgarbage",nullptr};
        for (int i = 0; kStrip[i]; ++i) { lua_pushnil(L); lua_setglobal(L, kStrip[i]); }
    }

    // ── What every script shares is read-only (WO-108) ──────────────────
    // All scripts of a Play run in one Lua state, so one that wrote `eng = nil`,
    // `eng.log = f`, `math.floor = nil` or `rawset(eng, ...)` broke every
    // other script. Our Lua guards tables (lua_guardtable,
    // third_party/lua/ENGINE_CHANGES.md): every write to one, raw included, is
    // checked, and reads cost what they did. After this:
    //   - each library and engine table (math, string, eng) is read-only;
    //   - the globals keep the engine's names (print, pairs, eng...), which a
    //     script cannot replace or remove; any other global is the scripts'
    //     own, made and shared as before;
    //   - the globals' and the strings' metatables are locked (__metatable).
    // A first version read the globals and the libraries through __index
    // views: 38 % slower on a loop of library calls (21 % for the globals
    // alone). Guarded tables cost nothing there, and 1 % on a loop of writes
    // to a script's own table. A write to a global is checked against the
    // engine's names: about 3 ns more each, 2.2 times as long on a loop that
    // does nothing else (BUG-0176; it was 5.6 times).
    static constexpr const char* kLocked = "locked";
    static void lockShared(lua_State* L) {
        lua_pushglobaltable(L);
        const int g = lua_gettop(L);
        lua_newtable(L);                                    // the engine's global names
        const int names = lua_gettop(L);
        lua_pushnil(L);
        while (lua_next(L, g)) {
            if (lua_istable(L, -1) && !lua_rawequal(L, -1, g)) lua_guardtable(L, -1);
            lua_pop(L, 1);
            lua_pushvalue(L, -1); lua_pushboolean(L, 1); lua_rawset(L, names);
        }
        lua_newtable(L);                                    // the globals' metatable
        lua_pushvalue(L, names); lua_setfield(L, -2, "__guard");
        lua_pushstring(L, kLocked); lua_setfield(L, -2, "__metatable");
        lua_guardtable(L, -1);
        lua_setmetatable(L, g);
        lua_guardtable(L, g);
        lua_guardtable(L, names);
        // Strings share one metatable, whose __index is the string library.
        lua_pushliteral(L, "");
        if (lua_getmetatable(L, -1)) {
            lua_pushstring(L, kLocked); lua_setfield(L, -2, "__metatable");
            lua_guardtable(L, -1);
            lua_pop(L, 1);
        }
        lua_pop(L, 1);
        lua_settop(L, g - 1);
    }

    // A script module may be opened if any file may: inside the project, an
    // ordinary file (script_paths.h). The canonical check alone let a pipe
    // inside the project block the game for ever (WO-108).
    bool validateScriptPath(const std::string& rel, std::filesystem::path& outFull) {
        const std::string why = m_host ? m_host->refuseFile(ScriptHost::FileKind::Script, rel)
                                       : std::string("there is no script host");
        if (!why.empty()) { LOG_ERROR("Script", "Rejected script path %s: %s", rel.c_str(), why.c_str()); return false; }
        outFull = std::filesystem::weakly_canonical(m_projectRoot / rel);
        return true;
    }

    int loadModule(const std::string& path) {
        if (m_stoppedPaths.count(path)) return LUA_NOREF;   // ran too long already
        ScriptWatchdog::Guard guard(m_watchdog, timeLimit());
        auto it = m_moduleRefs.find(path);
        if (it != m_moduleRefs.end()) return it->second;
        std::filesystem::path full;
        if (!validateScriptPath(path, full)) return LUA_NOREF;
        // Text only: Lua does not check bytecode, and a crafted binary chunk
        // crashed the game (BUG-0164). load() is stripped already.
        // Through the mount (WO-128): a shipped game's scripts are in its packs.
        std::vector<uint8_t> source;
        if (!content::mount().read(full, source)) {
            LOG_ERROR("Script", "load %s: cannot be read", path.c_str());
            return LUA_NOREF;
        }
        // Named by its path in the project: where the project lies would be in
        // every message a script catches, and its length moves the collector,
        // which a weak table shows (WO-143).
        const std::string chunk = "@" + std::filesystem::path(path).generic_string();
        if (luaL_loadbufferx(m_L, reinterpret_cast<const char*>(source.data()), source.size(), chunk.c_str(), "t") != LUA_OK) {
            LOG_ERROR("Script", "load %s: %s", path.c_str(), lua_tostring(m_L, -1));
            lua_pop(m_L, 1); return LUA_NOREF;
        }
        if (protectedCall(0, 1) != LUA_OK) {
            LOG_ERROR("Script", "run %s: %s", path.c_str(), errorText(m_L));
            if (m_watchdog.stopped()) m_stoppedPaths.insert(path);
            lua_pop(m_L, 1); return LUA_NOREF;
        }
        if (m_watchdog.stopped()) {   // it swallowed the stop: see finishDispatch
            LOG_ERROR("Script", "run %s: stopped: it ran longer than %.1f s", path.c_str(), timeLimit());
            m_stoppedPaths.insert(path);
            lua_pop(m_L, 1); return LUA_NOREF;
        }
        if (!lua_istable(m_L, -1)) {
            LOG_ERROR("Script", "%s must 'return' a table of methods", path.c_str());
            lua_pop(m_L, 1); return LUA_NOREF;
        }
        int ref = luaL_ref(m_L, LUA_REGISTRYINDEX);
        m_moduleRefs[path] = ref;
        std::error_code mec;
        m_moduleMtimes[path] = std::filesystem::last_write_time(full, mec);
        return ref;
    }

    void instantiate(flecs::entity e, const std::string& path) {
        ScriptWatchdog::Guard guard(m_watchdog, timeLimit());
        int moduleRef = loadModule(path);
        if (moduleRef == LUA_NOREF) return;
        // instance = setmetatable({ entity = <EngEntity> }, { __index = module })
        lua_newtable(m_L);                              // instance
        lua_rawgeti(m_L, LUA_REGISTRYINDEX, moduleRef); // module
        lua_newtable(m_L);                              // mt
        lua_pushvalue(m_L, -2);                         // module (dup)
        lua_setfield(m_L, -2, "__index");               // mt.__index = module
        lua_setmetatable(m_L, -3);                      // setmetatable(instance, mt)
        lua_pop(m_L, 1);                                // pop module
        lua_pushinteger(m_L, (lua_Integer)e.id());      // its EngEntity
        lua_setfield(m_L, -2, "entity");
        int instRef = luaL_ref(m_L, LUA_REGISTRYINDEX); // pop instance
        m_instances.push_back({ (flecs::entity_t)e.id(), instRef, moduleRef, false, path });
        dispatch(m_instances.back(), "onStart", false, 0.0f);
    }

    // Everything of the script's runs in here, under lua_pcall, finding its
    // method included: a metatable may make that lookup call the script's own
    // code, and an error there used to be outside any pcall, which Lua answers
    // by aborting the process (BUG-0126).
    // Stack: instance, method name (light userdata, a literal), then one
    // optional argument.
    static int callMethod(lua_State* L) {
        const char* method = static_cast<const char*>(lua_touserdata(L, 2));
        const int type = lua_getfield(L, 1, method);
        if (type == LUA_TNIL) return 0;             // it does not handle this
        if (type != LUA_TFUNCTION && !luaL_getmetafield(L, -1, "__call"))
            return luaL_error(L, "'%s' is a %s, not a function", method, lua_typename(L, type));
        if (type != LUA_TFUNCTION) lua_pop(L, 1);   // the __call
        const int nargs = lua_gettop(L) - 3;        // 0 or 1
        lua_pushvalue(L, 1);                        // self
        if (nargs == 1) lua_pushvalue(L, 3);
        lua_call(L, 1 + nargs, 0);
        return 0;
    }
    // The message for any error value: error(nil) and error({}) are legal, and
    // were logged as "(null)".
    static int describeError(lua_State* L) {
        if (lua_type(L, 1) == LUA_TSTRING) return 1;
        if (luaL_callmeta(L, 1, "__tostring") && lua_type(L, -1) == LUA_TSTRING) return 1;
        lua_pushfstring(L, "an error that is not text (%s)", luaL_typename(L, 1));
        return 1;
    }
    static const char* errorText(lua_State* L) {
        return lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1) : "an error that could not be described";
    }
    // Runs the function below its nargs arguments, with describeError.
    int protectedCall(int nargs, int nresults) {
        const int base = lua_gettop(m_L) - nargs;
        lua_pushcfunction(m_L, describeError);
        lua_insert(m_L, base);
        const int r = lua_pcall(m_L, nargs, nresults, base);
        lua_remove(m_L, base);
        return r;
    }
    // Stopped whatever the call returned: `return pcall(loop)` is a tail call
    // that catches the stop and returns through no check of the flag, so the
    // call ended "OK" and ran the whole limit every frame (BUG-0165).
    void finishDispatch(Instance& inst, const char* method, int nargs) {
        if (protectedCall(nargs, 0) != LUA_OK) {
            LOG_ERROR("Script", "%s: %s", method, errorText(m_L));
            lua_pop(m_L, 1);
            inst.errored = true;   // stop re-running a broken script
            if (m_watchdog.stopped()) stopModule(inst.moduleRef);
        } else if (m_watchdog.stopped()) {
            LOG_ERROR("Script", "%s: stopped: it ran longer than %.1f s", method, timeLimit());
            inst.errored = true;
            stopModule(inst.moduleRef);
        }
    }

    // instance:method([dt])
    void dispatch(Instance& inst, const char* method, bool hasDt, float dt) {
        ScriptWatchdog::Guard guard(m_watchdog, timeLimit());
        lua_pushcfunction(m_L, callMethod);
        lua_rawgeti(m_L, LUA_REGISTRYINDEX, inst.ref);
        lua_pushlightuserdata(m_L, const_cast<char*>(method));
        if (hasDt) lua_pushnumber(m_L, dt);
        finishDispatch(inst, method, hasDt ? 3 : 2);
    }

    // Like dispatch(), but passes another entity as the sole argument:
    // instance:method(other). Used for collision callbacks.
    void dispatchEntity(Instance& inst, const char* method, flecs::entity_t otherId) {
        ScriptWatchdog::Guard guard(m_watchdog, timeLimit());
        lua_pushcfunction(m_L, callMethod);
        lua_rawgeti(m_L, LUA_REGISTRYINDEX, inst.ref);
        lua_pushlightuserdata(m_L, const_cast<char*>(method));
        lua_pushinteger(m_L, (lua_Integer)otherId);    // its EngEntity
        finishDispatch(inst, method, 3);
    }

    // What the observer noted since the last frame, each entity looked at
    // as it is now: a script given starts (onStart), one taken or whose
    // entity died ends (onDestroy), one given another path ends and starts
    // again; noted twice, the second finds it done. A quiet frame has none.
    // Called inside the frame's script scope, before the loop.
    void adoptScripts(flecs::world& gw) {
        if (m_scriptEvents.empty() || gw.c_ptr() != m_observedWorld) return;
        std::vector<flecs::entity_t> noted;
        noted.swap(m_scriptEvents);   // an onStart that gives a script notes it for the next frame
        for (const flecs::entity_t id : noted) {
            size_t at = 0;
            while (at < m_instances.size() && m_instances[at].id != id) ++at;
            const flecs::entity e(gw, id);
            const ScriptComponent* sc = e.is_alive() ? e.try_get<ScriptComponent>() : nullptr;
            const std::string path = sc ? sc->scriptPath : std::string();
            if (at < m_instances.size()) {
                if (path == m_instances[at].path) continue;   // still the same script
                endInstance(at);
            }
            if (!path.empty()) instantiate(e, path);
        }
    }
    // Its onDestroy, then gone.
    void endInstance(size_t at) {
        Instance inst = std::move(m_instances[at]);
        m_instances.erase(m_instances.begin() + (std::ptrdiff_t)at);
        if (!inst.errored) dispatch(inst, "onDestroy", false, 0.0f);
        if (m_L) luaL_unref(m_L, LUA_REGISTRYINDEX, inst.ref);
    }
    void endScriptStream() {
        if (m_observedWorld && !ecs_is_fini(m_observedWorld) && m_scriptObserver.is_alive())
            m_scriptObserver.destruct();
        m_scriptObserver = flecs::entity();
        m_observedWorld = nullptr;
        m_scriptEvents.clear();
    }

    Instance* findInstance(flecs::entity_t id) {
        for (auto& inst : m_instances) if (inst.id == id) return &inst;
        return nullptr;
    }

    void bindAudio(flecs::world& gw) {
        if (const AudioServiceRef* ref = gw.try_get<AudioServiceRef>())
            m_host->setAudioService(ref->svc);
    }
    void bindPhysics(flecs::world& gw) {
        if (const PhysicsServiceRef* ref = gw.try_get<PhysicsServiceRef>())
            m_host->setPhysicsService(ref->svc);
    }
    // Scan autorun directories for .lua files. For each one, create a
    // headless entity with Name + ScriptComponent and add it to the init
    // list. Canonical location is <assets>/scripts/autorun (v2 layout);
    // <project>/scripts/autorun is the legacy fallback.
    void collectAutorunScripts(flecs::world& gw,
                               std::vector<Init>& toInit) {
        namespace fs = std::filesystem;
        // No project, no content: a code-first engine (the C API with no
        // project_path, a test, a tool) runs no autorun scripts. With both
        // roots empty the paths below are RELATIVE, and used to resolve
        // against the working directory, so running any program from a
        // folder with scripts/autorun/ ran that folder's scripts (found
        // running eng_window_manual from the repository root, WO-070).
        if (m_projectRoot.empty()) return;
        // Through the mount (WO-128), sorted: packed or loose, the same order.
        std::vector<fs::path> scripts = content::mount().list(m_assetsRoot / "scripts" / "autorun", ".lua");
        if (scripts.empty())
            scripts = content::mount().list(m_projectRoot / "scripts" / "autorun", ".lua");   // legacy layout

        std::error_code ec;
        for (const fs::path& script : scripts) {
            std::string relPath = fs::relative(script, m_projectRoot, ec).generic_string();   // / on every OS
            if (ec) continue;

            // Create a headless entity for this autorun script
            std::string label = "[autorun] " + script.stem().string();
            flecs::entity e = gw.entity();
            e.set<Name>({label});
            e.set<Transform>({});      // required by scene queries
            e.set<ScriptComponent>({relPath});

            toInit.push_back({e, relPath});
            m_autorunEntities.push_back(e.id());
            LOG_INFO("Script", "Autorun: %s → %s", label.c_str(), relPath.c_str());
        }
    }

    void clearInstances() {
        if (m_L) for (auto& inst : m_instances) luaL_unref(m_L, LUA_REGISTRYINDEX, inst.ref);
        m_instances.clear();
    }
    void clearModules() {
        // order-free: the registry slots a script cannot see.
        if (m_L) for (auto& kv : m_moduleRefs) luaL_unref(m_L, LUA_REGISTRYINDEX, kv.second);
        m_moduleRefs.clear();
        m_stoppedPaths.clear();
        m_moduleMtimes.clear();
    }

    // ── Live script reload ───────────────────────────────────────────────
    bool anyScriptChanged() const {
        namespace fs = std::filesystem;
        // order-free: whether any changed.
        for (const auto& [path, seen] : m_moduleMtimes) {
            std::error_code ec;
            auto t = fs::last_write_time(m_projectRoot / path, ec);
            if (!ec && t != seen) return true;
        }
        return false;
    }
    // Rebuild every script instance from fresh sources. Script-local state
    // resets (onDestroy -> onStart); entities and the world are untouched.
    void reloadScripts(flecs::world& gw) {
        LOG_INFO("Script", "Source change detected — reloading scripts");
        for (auto& inst : m_instances)
            if (!inst.errored) dispatch(inst, "onDestroy", false, 0.0f);
        clearInstances();
        clearModules();

        std::vector<Init> toInit;
        gw.query_builder<ScriptComponent>().build()
            .each([&](flecs::entity e, ScriptComponent& sc) {
                if (!sc.scriptPath.empty()) toInit.push_back({e, sc.scriptPath});
            });
        gw.defer_begin();
        for (auto& i : toInit) instantiate(i.e, i.path);
        endScope(gw);
        LOG_SUCCESS("Script", "Reloaded %zu script instance(s)", m_instances.size());
    }

    lua_State*  m_L    = nullptr;
    ScriptHost* m_host = nullptr;   // runtime-owned, given in the ProviderContext
    std::filesystem::path m_projectRoot;
    std::filesystem::path m_assetsRoot;
    bool m_given = false;   // made with a ProviderContext (the registry's way)
    std::unordered_map<std::string,int> m_moduleRefs;
    std::unordered_map<std::string,std::filesystem::file_time_type> m_moduleMtimes;
    std::vector<Instance>        m_instances;
    std::vector<flecs::entity_t> m_autorunEntities;  // headless entities for autorun scripts
    std::unordered_set<std::string> m_stoppedPaths;  // scripts that ran too long, until the next reload
    ScriptWatchdog m_watchdog{&lua_requestinterrupt};
    float m_reloadTimer = 0.0f;
    flecs::entity                m_scriptObserver;    // ScriptComponent, while a Play runs
    flecs::world_t*              m_observedWorld = nullptr;
    std::vector<flecs::entity_t> m_scriptEvents;      // entities it noted since the last update
};
