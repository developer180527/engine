#pragma once
#include <functional>
#include <algorithm>
#include <unordered_map>
#include <memory>
#include <flecs.h>
#include <cctype>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <string>
#include <string_view>
#include <unordered_set>
#include <array>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <utility>
#include "core/transform.h"
#include "components/transform_hierarchy.h"   // safeReparent (depth/cycle-guarded parenting)
#include "core/debug_draw.h"
#include "components/name.h"
#include "components/mesh_renderer.h"
#include "components/change_stream.h"   // declared writes (WO-072)
#include "runtime/scripting/script_paths.h"
#include "runtime/input/input.h"
#include "runtime/input/input_event.h"
#include "core/logger.h"
#include "runtime/scripting/script_services.h"
#include "runtime/platform/platform.h"
#include "components/world_query_cache.h"
#include "runtime/services/asset_service.h"
#include "project/project_context.h"
#include "runtime/services/scene_service.h"
#include "runtime/services/nav_service.h"
#include "runtime/sim_command.h"
#include "runtime/sim_intent.h"
#include "components/entity_id.h"
#include "components/timers.h"

struct lua_State;

// ── keyFromName ────────────────────────────────────────────────────────────
// Map a script-facing key name ("W", "Space", "Left") to a Key. Single
// letters/digits ARE their ASCII uppercase code and named keys use Key's
// fixed numbers (input_event.h) — no dependency on enum member names. Unknown -> (Key)0, a never-set slot, so isKeyDown returns false.
inline Key keyFromName(const char* name) {
    if (!name || !name[0]) return (Key)0;
    if (!name[1]) { // single char
        char c = name[0];
        if (c >= 'a' && c <= 'z') c = char(c - 'a' + 'A');
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) return (Key)c;
    }
    struct Named { const char* n; int code; };
    static const Named kTable[] = {
        {"Space",32},{"Escape",256},{"Enter",257},{"Return",257},{"Tab",258},
        {"Backspace",259},{"Delete",261},{"Right",262},{"Left",263},
        {"Down",264},{"Up",265},
        {"LeftShift",340},{"LeftControl",341},{"LeftCtrl",341},{"LeftAlt",342},
        {"RightShift",344},{"RightControl",345},{"RightAlt",346},
    };
    for (const auto& k : kTable) {
        const char* a = name; const char* b = k.n; bool eq = true;
        while (*a && *b) { if (std::tolower(*a) != std::tolower(*b)) { eq = false; break; } ++a; ++b; }
        if (eq && !*a && !*b) return (Key)k.code;
    }
    return (Key)0;
}

// ── ScriptHost ─────────────────────────────────────────────────────────────
// THE scripting contract. The engine owns one ScriptHost per running world.
// Every backend (Lua, Python, blueprint) is a frontend that exposes these
// methods to its language. Keep this surface STABLE and MINIMAL — changing it
// breaks scripts in every language at once.
//
// Threading/iteration note for backends: create/destroy/setParent are
// structural ECS changes. Backends iterating script entities must perform them
// outside a locked query (defer_begin/defer_end) — same rule as the editor.
class ScriptHost {
public:
    explicit ScriptHost(flecs::world* world) : m_world(world) {}
    void setWorld(flecs::world* w) {                // bound per Play
        // Destroy the PREVIOUS bind's observers first. "Observers die with
        // the world" is only true if the world dies before the next bind —
        // false in InPlace mode, where every Play/Stop re-binds the immortal
        // m_ecs (2 leaked observers per cycle), and lethal at shutdown: the
        // OnRemove lambda captures `this`, and ~EngineRuntime destroys the
        // ScriptHost BEFORE m_ecs (reverse member order), so m_ecs tearing
        // down Name entities would fire into a freed host. Call sites keep
        // the outgoing world alive across this call (stopSimulation unbinds
        // before m_gameWorld.reset()), making destruct() safe here.
        if (m_nameObsSet)    { m_nameObsSet.destruct();    m_nameObsSet    = flecs::entity(); }
        if (m_nameObsRemove) { m_nameObsRemove.destruct(); m_nameObsRemove = flecs::entity(); }
        // Belt-and-braces: if a host is ever destroyed while still bound
        // (destruct() above never ran), surviving lambdas must go inert
        // instead of touching the dead host. They hold a weak token; the
        // token dies with the host (and is renewed per bind).
        m_aliveToken = std::make_shared<char>();
        m_world = w;
        m_nameQuery.reset();   // old world may be destroyed — drop its query
        // Name index: O(1) find() (the linear Name scan was a sleeper once
        // spawners exist). Observers keep it fresh. Primed with pre-existing
        // names.
        m_nameIndex.clear();
        m_pendingParents.clear();
        if (!w) return;
        // The world's timers (components/timers.h): made here, outside any
        // deferred scope, so a timer made inside one is there at once.
        // New each Play, in place too: the last one's ended with it.
        const SimRandom* random = w->try_get<SimRandom>();
        w->set<Timers>(Timers(random ? random->seed : 0));
        std::weak_ptr<char> alive = m_aliveToken;
        m_nameObsSet = w->observer<const Name>().event(flecs::OnSet)
            .each([this, alive](flecs::entity e, const Name& n) {
                if (alive.expired()) return;   // host died while bound
                m_nameIndex[n.value] = e.id();
            });
        m_nameObsRemove = w->observer<const Name>().event(flecs::OnRemove)
            .each([this, alive](flecs::entity e, const Name& n) {
                if (alive.expired()) return;   // world outlived the host
                auto it = m_nameIndex.find(n.value);
                if (it != m_nameIndex.end() && it->second == e.id())
                    m_nameIndex.erase(it);
            });
        w->each([this](flecs::entity e, const Name& n) {
            m_nameIndex[n.value] = e.id();
        });
    }
    // The session's seed, from the runtime before any script starts.
    void     setSimSeed(uint64_t s) { m_simSeed = s; }
    uint64_t simSeed() const        { return m_simSeed; }
    void     beginSession() { ++m_epoch; } // invalidates entity refs from prior plays
    uint32_t epoch() const  { return m_epoch; }

    // Where the scripting backend starts its scripts: the runtime calls this once
    // per session, after every plugin and kit has started and the scene's data for
    // the kits' components is in place. A script's onStart can then use both.
    void setStartScripts(std::function<void(flecs::world&)> fn) { m_startScripts = std::move(fn); }
    void startScripts(flecs::world& w) { if (m_startScripts) m_startScripts(w); }

    // A Lua library beside the built-in one: the C API's `eng` (src/capi/eng_lua.cpp,
    // DR-0028). The host sets it before plugins attach; the scripting provider
    // installs it into its Lua state before the shared tables are locked, and
    // stops it when a Play stops, so what it took of the world is let go then.
    struct LuaLibrary {
        void (*install)(lua_State* L, void* state) = nullptr;
        void (*stop)(void* state) = nullptr;
        std::shared_ptr<void> state;
    };
    void setLuaLibrary(LuaLibrary lib) { m_luaLibrary = std::move(lib); }
    const LuaLibrary& luaLibrary() const { return m_luaLibrary; }
    void installLuaLibrary(lua_State* L) { if (m_luaLibrary.install) m_luaLibrary.install(L, m_luaLibrary.state.get()); }
    void stopLuaLibrary() { if (m_luaLibrary.stop) m_luaLibrary.stop(m_luaLibrary.state.get()); }

    // A script scope's deferral ends (onUpdate, onPostPhysics, the start and a
    // reload): what its scripts queued is in flecs now. Their queued parents go
    // too, once nothing is deferred: kept, they went stale as soon as anything
    // else reparented (a kit, the scene), and a later scope in the same tick
    // checked cycles against them, letting C:setParent(A) close a loop that
    // flecs aborts on (BUG-0167).
    void endScriptScope(flecs::world& w) {
        w.defer_end();
        if (!w.is_deferred()) m_pendingParents.clear();
    }

    // Backend sets per-frame state before dispatching onUpdate.
    void setFrame(float dt, double elapsed, uint64_t frame) {
        m_dt = dt; m_elapsed = elapsed; m_frame = frame;
        m_pendingParents.clear();   // between ticks nothing is queued
    }

    // ── Entity ──────────────────────────────────────────────────────────
    // Engine and flecs own entities too (components, systems, modules, the flecs
    // root), and names reach them: destroying what a script found as "flecs" aborted the
    // process (BUG-0125). Gameplay never sees them.
    static bool isEngineEntity(flecs::entity e) {
        if (!e.id()) return false;
        for (int i = 0; e && e.id() && i < 128; e = e.target(flecs::ChildOf), ++i)
            if ((uint32_t)e.id() < EcsFirstUserEntityId || e.has<flecs::Component>() || e.has(flecs::Module) ||
                e.has(flecs::System) || e.has(flecs::Observer) || e.has(flecs::Query)) return true;
        return false;
    }
    // Names gameplay may create. Why not, or null.
    const char* badName(const char* name) const {
        if (!name) return "no name";
        if (std::strlen(name) > kMaxNameLength) return "the name is too long";
        if (name[0] == '#') return "a name starting with '#' means an entity number";
        // "::" nests, as it always has; only empty parts are refused.
        const std::string_view n = name;
        for (size_t at = 0, next; (next = n.find("::", at)) != std::string_view::npos; at = next + 2)
            if (next == at) return "an empty part between '::'";
        if (n.size() >= 2 && n.substr(n.size() - 2) == "::") return "an empty part after '::'";
        for (size_t end = n.find("::"); ; end = n.find("::", end + 2)) {
            const std::string part(n.substr(0, end));
            if (!part.empty() && isEngineEntity(m_world->lookup(part.c_str()))) return "the engine uses that name";
            if (end == std::string_view::npos) break;
        }
        return nullptr;
    }
    static constexpr size_t kMaxNameLength = 1024;
    // Usable by a call: in the bound world and alive. Every verb below checks,
    // because asking flecs about a dead entity aborts it (BUG-0123).
    bool live(flecs::entity e) const {
        return m_world && e.id() && ecs_is_valid(m_world->c_ptr(), e.id()) && ecs_is_alive(m_world->c_ptr(), e.id());
    }

    // Null, with the reason in the log, for a name that cannot be used.
    flecs::entity create(const char* name) {
        if (const char* why = badName(name)) {
            LOG_WARN("Script", "create: %s", why);
            return flecs::entity();
        }
        Transform t{}; t.position = {0,0,0}; t.rotation = {0,0,0,1}; t.scale = {1,1,1};
        flecs::entity e = m_world->entity(name[0] ? name : nullptr);
        return e.set<Transform>(t).set<Name>({name});
    }
    void          destroy(flecs::entity e)            { if (live(e) && !isEngineEntity(e)) e.destruct(); }
    flecs::entity find(const char* name) {
        // Scene entities are named via the Name component, not flecs' builtin
        // name. HOT PATH: the observer-maintained index answers in O(1);
        // hits are re-verified (renames leave stale keys) and healed.
        auto it = m_nameIndex.find(name);
        if (it != m_nameIndex.end()) {
            flecs::entity e = m_world->entity(it->second);
            const Name* n = e.is_alive() ? e.try_get<Name>() : nullptr;
            if (n && n->value == name) return e;
            m_nameIndex.erase(it);   // stale (renamed/died) — heal
        }
        // COLD: full scan, healing the index on a hit.
        flecs::entity found;
        m_nameQuery.get(*m_world).each([&](flecs::entity e, const Name& n) {
            if (!found && n.value == name) found = e;
        });
        if (found) { m_nameIndex[name] = found.id(); return found; }
        found = m_world->lookup(name);   // flecs-named (script-created) entities
        return isEngineEntity(found) ? flecs::entity() : found;
    }
    bool          isAlive(flecs::entity e) const      { return live(e); }
    void          setParent(flecs::entity c, flecs::entity p) {
        if (!live(c) || !live(p) || isEngineEntity(c) || isEngineEntity(p)) return;
        safeReparent(c, p, &m_pendingParents);   // refuses cycles + over-deep chains (flecs abort)
    }
    // What scripts have parented in the scope now deferred: the C API's
    // engSetEntityParent checks cycles and depth against it as setParent does.
    PendingParents* pendingParents() { return &m_pendingParents; }
    void          clearParent(flecs::entity c)        {
        if (!live(c) || isEngineEntity(c)) return;
        c.remove(flecs::ChildOf, flecs::Wildcard);
        if (m_world->is_deferred()) m_pendingParents.set(c.id(), 0);
    }

    // ── Transform (only typed component for v1) ─────────────────────────
    bool hasTransform(flecs::entity e) const          { return live(e) && e.has<Transform>(); }
    bool getTransform(flecs::entity e, Transform& out) const {
        if (!live(e)) return false;
        const Transform* t = e.try_get<Transform>();
        if (!t) return false;
        out = *t; return true;
    }
    void setTransform(flecs::entity e, const Transform& t) {
        if (!finite({t.position.x, t.position.y, t.position.z, t.rotation.x, t.rotation.y, t.rotation.z,
                     t.rotation.w, t.scale.x, t.scale.y, t.scale.z}, "setTransform")) return;
        if (live(e) && !isEngineEntity(e)) e.set<Transform>(t);
    }
    // NaN and infinity are refused at the door: one in a pose reaches physics,
    // which asserts, and spreads (BUG-0128). Warned once for each verb's name.
    // 3e38 is finite, and its square is not: physics asserts on those as well.
    static constexpr float kMaxMagnitude = 1e9f;
    bool finite(std::initializer_list<float> vs, const char* verb) {
        for (float v : vs)
            if (!std::isfinite(v) || std::fabs(v) > kMaxMagnitude) {
                if (m_warnedFinite.insert(verb).second)
                    LOG_WARN("Script", "%s: refused a value that is not a number, or is beyond %g (shown once)", verb, kMaxMagnitude);
                return false;
            }
        return true;
    }

    // ── Input ───────────────────────────────────────────────────────────
    bool  keyDown(const char* key)    const { return Input::isKeyDown(keyFromName(key)); }
    bool  keyPressed(const char* key) const { return Input::isKeyPressed(keyFromName(key)); }
    float axis(const char* name)      const { return Input::getAxis(name); }
    bool  mouseDown(int button)       const { return Input::isMouseDown((MouseButton)button); }
    void  mouseDelta(float& dx, float& dy) const { dx = Input::mouseDeltaX(); dy = Input::mouseDeltaY(); }

    // ── Time ────────────────────────────────────────────────────────────
    float    dt()      const { return m_dt; }
    double   elapsed() const { return m_elapsed; }
    uint64_t frame()   const { return m_frame; }

    // ── Log ─────────────────────────────────────────────────────────────
    void logInfo (const char* m) const { LOG_INFO ("Script", "%s", m); }
    void logWarn (const char* m) const { LOG_WARN ("Script", "%s", m); }
    void logError(const char* m) const { LOG_ERROR("Script", "%s", m); }

    // ── Physics (no-op + ONE warning until a service is registered) ─────
    // The optional services fail safe but not silent: the first call against
    // an unbound service logs once, so "my impulse does nothing" is a log
    // line away from "is JoltPlugin attached / is the simulation running?".
    // Split the incoming entity into the (world, id) pair the services take —
    // sourced from the host's bound world, not the entity's bundled one.
    // ── Impulse, SetVelocity and charJump SUBMIT ────────────────────────
    // Like charMove and teleport, so everything the simulation is told reaches
    // the tick's command record: a replay's per-tick command digest could not
    // see an impulse or a jump that went straight to the backend, and neither
    // could a take. Same EntityId requirement and the same fallback — an entity
    // with no stable id, or a host with no fixed step, keeps the direct path.
    //
    // TIMING MOVES WITH IT, kit-visibly: the change lands when the tick's
    // commands are dispatched (after onUpdate, before the physics step) instead
    // of at the call, so getVelocity() later in the same onUpdate reads the
    // value from before. Nothing in the tree does that; `Kits/` is gitignored
    // and not visible here.
    void applyImpulse(flecs::entity e, float x, float y, float z) {
        if (!live(e) || !finite({x, y, z}, "applyImpulse")) return;
        if (const uint64_t id = commandTarget(e)) {
            m_commands->submit(simcmd::phys::impulse(
                id, simcmd::Source::Gameplay, x, y, z));
            return;
        }
        if (auto* p = physicsOrWarn()) p->applyImpulse(*m_world,e.id(),x,y,z);
    }
    void setVelocity(flecs::entity e, float x, float y, float z) {
        if (!live(e) || !finite({x, y, z}, "setVelocity")) return;
        if (const uint64_t id = commandTarget(e)) {
            m_commands->submit(simcmd::phys::velocity(
                id, simcmd::Source::Gameplay, x, y, z));
            return;
        }
        if (auto* p = physicsOrWarn()) p->setVelocity(*m_world,e.id(),x,y,z);
    }
    bool getVelocity (flecs::entity e, float& x, float& y, float& z) { if (!live(e)) return false; auto* p = physicsOrWarn(); return p ? p->getVelocity(*m_world,e.id(),x,y,z) : false; }
    RaycastHit raycast(float ox,float oy,float oz, float dx,float dy,float dz, float maxDist) {
        if (!finite({ox, oy, oz, dx, dy, dz}, "raycast") || std::isnan(maxDist)) return RaycastHit{};
        auto* p = physicsOrWarn();
        return p ? p->raycast(ox,oy,oz,dx,dy,dz,maxDist) : RaycastHit{};
    }
    void setPhysicsService(IPhysicsService* s) { m_physics = s; if (s) m_warnedPhysics = false; }

    // ── Character controller (same warn-once contract) ──────────────────
    // charMove SUBMITS rather than acts. JoltPlugin::charMove stored its
    // argument, so the last caller in a tick erased every earlier one: input
    // plus knockback, or AI plus a scripted nudge, produced whichever result
    // plugin registration order happened to select. As a contribution it
    // composes instead — see runtime/move_compose.h for the rule.
    //
    // TIMING CHANGES with it, and this is kit-visible: the movement used to be
    // stored the moment the script called, and now applies when the tick's
    // contributions are composed, just before the physics step. Within one tick
    // the outcome is the same for a single caller; a script that called
    // charMove and then read velocity back in the same tick would see the old
    // value. Nothing in the tree does, but `Kits/` and `fps_shooter/` are
    // gitignored and no test here can see them.
    //
    // ── THE FALLBACK, AND WHY IT IS NOT A CHOICE ────────────────────────
    // A command names its target by EntityId, because a command stream outlives
    // the process. Entities built in code rather than loaded from a scene may
    // have none, and one cannot simply be assigned here: generateEntityId() is
    // seeded from std::random_device, so minting ids inside the simulation puts
    // a random value into a hashed component and the determinism gate goes red
    // on the next run. So an entity with no stable id keeps the OLD direct
    // path, loudly and once. It moves; it just does not compose. (Since
    // WO-097, mintEntityId gives replayable ids inside a simulation, so this
    // could mint one; it has not been changed to.)
    void charMove(flecs::entity e, float vx, float vz) {
        if (!live(e) || !finite({vx, vz}, "charMove")) return;
        if (m_commands) {
            const EntityId* id = e.try_get<EntityId>();
            if (id && id->value) {
                m_commands->submit(simcmd::move::contribution(
                    id->value, simcmd::Source::Gameplay, vx, vz, 0.0f,
                    simcmd::move::Mode::Additive));
                return;
            }
            if (!m_warnedCharNoId) {
                m_warnedCharNoId = true;
                LOG_WARN("Script", "charMove on an entity with no EntityId — "
                         "moving it directly, WITHOUT composition, so a second "
                         "system steering it this tick will still be lost");
            }
        }
        if (auto* p = physicsOrWarn()) p->charMove(*m_world,e.id(),vx,vz);
    }
    // Bound by the runtime for the length of a session; null in the editor and
    // in any host with no fixed step, where the direct path above is correct.
    void setCommandBuffer(simcmd::Buffer* b) { m_commands = b; }
    // A session is running and is not taking commands now: outside onUpdate.
    bool commandsClosed() const { return m_commands && !m_commands->submissionOpen(); }

    // ── Intents: what simulation code reads INSTEAD of the device ───────
    // Bound by the runtime for a session, like the command buffer. Code that
    // reads these replays; code that reads the device (actionDown, axis) reads
    // the live input even during a replay, and diverges.
    void setIntentSource(const simintent::Buffer* intents,
                         simintent::ActionSet* actions,
                         std::function<void(uint64_t)> setLocalController) {
        m_intentBuf = intents; m_actionSet = actions;
        m_setLocalController = std::move(setLocalController);
    }
    const simintent::Intent* intentFor(flecs::entity e) const {
        if (!m_intentBuf || !live(e)) return nullptr;
        const EntityId* id = e.try_get<EntityId>();
        return (id && id->value) ? m_intentBuf->find(id->value) : nullptr;
    }
    int32_t intentDeclareAction(const char* name) {
        return (m_actionSet && name) ? m_actionSet->declare(name) : -1;
    }
    int32_t intentActionBit(const char* name) const {
        return (m_actionSet && name) ? m_actionSet->indexOf(name) : -1;
    }
    bool intentSetLocalController(flecs::entity e) {
        if (!m_setLocalController || !live(e)) return false;
        const EntityId* id = e.try_get<EntityId>();
        if (!id || !id->value) return false;
        m_setLocalController(id->value);
        return true;
    }

    // ── teleport — the pose change gameplay IS allowed to make ──────────
    // Writing `t.position` on an entity with a dynamic body does nothing: the
    // physics write-back overwrites it from the body at the end of the step,
    // silently (BUG-0057). That has to stay true — two authorities over one
    // pose is the defect this architecture removes — so the intent gets a name
    // instead. As a command it is ordered with the rest of the tick, and the
    // body pose, the Transform and the interpolation history move together
    // with velocity cleared.
    //
    // Same EntityId requirement and same fallback as charMove above; here the
    // fallback is unambiguous, because a direct teleport is exactly what the
    // command would have executed, only unordered.
    bool teleport(flecs::entity e, float x, float y, float z) {
        if (!live(e) || isEngineEntity(e) || !finite({x, y, z}, "teleport")) return false;
        if (m_commands) {
            const EntityId* id = e.try_get<EntityId>();
            if (id && id->value)
                return m_commands->submit(simcmd::tele::to(
                    id->value, simcmd::Source::Gameplay, x, y, z));
        }
        auto* p = physicsOrWarn();
        const bool moved = p && p->teleport(*m_world, e.id(), x, y, z, nullptr);
        // No body, or no service: the Transform is still the caller's to set,
        // and for an entity physics does not own it is the whole operation.
        if (Transform* t = e.try_get_mut<Transform>()) {
            t->position = {x, y, z};
            changes::markChanged<Transform>(e);   // in place: declared (WO-072)
        }
        return moved;
    }
    void charJump(flecs::entity e, float speed) {
        if (!live(e) || !finite({speed}, "charJump")) return;
        if (const uint64_t id = commandTarget(e)) {
            m_commands->submit(simcmd::phys::jump(
                id, simcmd::Source::Gameplay, speed));
            return;
        }
        if (auto* p = physicsOrWarn()) p->charJump(*m_world,e.id(),speed);
    }
    bool charGrounded(flecs::entity e)                 { if (!live(e)) return false; auto* p = physicsOrWarn(); return p ? p->charIsGrounded(*m_world,e.id()) : false; }

    // ── Audio (no-op + ONE warning until a service is registered) ───────
    uint32_t playSound  (const char* path)                          { auto* a = audioOrWarn(); return a ? a->play(path) : 0; }
    uint32_t playSoundAt(const char* path, float x, float y, float z) { auto* a = audioOrWarn(); return a ? a->playAt(path,x,y,z) : 0; }
    void     stopSound  (uint32_t handle)                           { if (auto* a = audioOrWarn()) a->stop(handle); }
    void     setAudioService(IAudioService* s) { m_audio = s; if (s) m_warnedAudio = false; }

    // ── Navigation (engine-owned NavService; no-op until a navmesh is baked) ──
    void setNavService(nav::NavService* n) { m_nav = n; }
    // Named locals rather than `(const float[3]){...}` compound literals:
    // those are C99, accepted by Clang in C++ only as a GNU extension, and
    // rejected outright by GCC ("taking address of temporary array").
    int  navFindPath(float sx, float sy, float sz, float ex, float ey, float ez,
                     float* out, int maxPoints) const {
        if (!m_nav) return 0;
        const float start[3] = { sx, sy, sz };
        const float end[3]   = { ex, ey, ez };
        return m_nav->findPath(start, end, out, maxPoints);
    }
    bool navProject(float x, float y, float z, float* out) const {
        if (!m_nav) return false;
        const float p[3] = { x, y, z };
        return m_nav->projectPoint(p, out);
    }
    bool navReady() const { return m_nav && m_nav->ready(); }

    // ── Assets (sync cooked-asset loading via AssetService) ────────────
    // Returns uint32_t handle IDs (0 = invalid) for FFI compatibility.
    // All load calls are synchronous — they do file I/O + bgfx handle
    // creation on the calling thread. Suitable for preload phases and
    // small assets; async loading comes in a later step.
    void setAssetService(AssetService* s) { m_assetService = s; }

    // ── Cursor (mouse-look capture) — routed to the platform ───────────────
    void setPlatform(IPlatform* p) { m_platform = p; }
    void setCursorCaptured(bool captured) {
        // With a host owning the cursor (the editor) the game's call is a
        // wish the host applies where it can (the Game View in its window).
        if (m_platform && !m_cursorFromHost)
            m_platform->setCursorMode(captured ? CursorMode::Captured
                                               : CursorMode::Normal);
        m_cursorCaptured = captured;
        m_cursorAsked = true;
    }
    bool cursorCaptured() const { return m_cursorCaptured; }
    // The game has said what it wants of the cursor, this session.
    bool cursorAsked() const { return m_cursorAsked; }
    void setCursorFromHost(bool on) { m_cursorFromHost = on; }
    // A session's end: the next one has asked nothing yet.
    void forgetCursorWish() { m_cursorCaptured = false; m_cursorAsked = false; }

    // ── Debug draw (engineDraw* -> per-frame line collector) ───────────────
    void setDebugDraw(dbg::DebugDraw* d) { m_debugDraw = d; }
    dbg::DebugDraw* debugDraw() const { return m_debugDraw; }

    // ── Animation — DELEGATED to the runtime's IAnimService ────────────────
    // ScriptHost is a coordinator, not an implementation (god-object guard,
    // per the July 2026 API review): the C API contract stays here, the
    // policy lives in runtime/services/anim_service.h.
    void setAnimService(IAnimService* s) { m_anim = s; }

    // How long one call into a script may run, in seconds; 0 is no limit.
    // The project's scripting.timeLimitSeconds (WO-108).
    void   setTimeLimit(double seconds) { m_timeLimit = seconds; }
    double timeLimit() const { return m_timeLimit; }

    AnimState animState(flecs::entity e) const { return live(e) && m_anim ? m_anim->state(*m_world, e.id()) : AnimState::None; }
    bool animPlay(flecs::entity e, const char* clipPath, float fade) {
        return live(e) && m_anim && m_anim->play(*m_world, e.id(), clipPath, fade);
    }
    void animSetSpeed(flecs::entity e, float s)    { if (live(e) && m_anim) m_anim->setSpeed(*m_world, e.id(), s); }
    void animSetLooping(flecs::entity e, bool l)   { if (live(e) && m_anim) m_anim->setLooping(*m_world, e.id(), l); }
    void animSetPlaying(flecs::entity e, bool p)   { if (live(e) && m_anim) m_anim->setPlaying(*m_world, e.id(), p); }
    bool animIsPlaying(flecs::entity e) const      { return live(e) && m_anim && m_anim->isPlaying(*m_world, e.id()); }
    float animTime(flecs::entity e) const          { return live(e) && m_anim ? m_anim->time(*m_world, e.id()) : 0.0f; }
    float animDuration(flecs::entity e) const      { return live(e) && m_anim ? m_anim->duration(*m_world, e.id()) : 0.0f; }

    // ── Which files a script may open (WO-108, script_paths.h) ─────────
    // The scripting backend gives the project's roots; each kind of file is
    // looked up where the service that opens it looks.
    enum class FileKind { Script, Cooked, Scene, Audio };
    void setFileRoots(std::filesystem::path project, std::filesystem::path assets) {
        m_fileRoot = script_paths::resolved(project);
        m_fileProject = std::move(project);
        m_fileAssets = std::move(assets);
    }
    // Why a script may not open `name` as `kind`; empty if it may.
    std::string refuseFile(FileKind kind, std::string_view name) const {
        std::filesystem::path base;
        switch (kind) {
            case FileKind::Script: base = m_fileProject; break;
            case FileKind::Cooked: if (m_assetService) base = m_assetService->cacheRoot(); break;
            case FileKind::Scene:  if (m_sceneService) base = m_sceneService->cacheRoot(); break;
            case FileKind::Audio:  base = m_fileAssets; break;
        }
        // Each kind's folder resolved once, again only if its service moves it.
        std::lock_guard<std::mutex> lk(m_fileBaseLock);
        auto& [raw, real] = m_fileBases[static_cast<size_t>(kind)];
        if (raw != base) { raw = base; real = script_paths::resolved(base); m_fileAnswers.clear(); }
        // One answer per path per frame. Every check asks the file system
        // (an lstat at least), and on Windows that is many times dearer: a
        // script requesting one mesh 4000 times a frame took 20 s on a Mac
        // and over 240 s on Windows (script_torture async_same_key_hammer,
        // CI run 49416503253). A file that appears, goes or becomes a link
        // during a frame is seen from the next one, and within 100 ms when no
        // frames run (the editor, loading), so a path that became a link out
        // of the project is never allowed on an old answer for long. Bounded:
        // a script naming endless new paths clears it instead of growing it.
        const auto now = std::chrono::steady_clock::now();
        if (m_fileAnswersFrame != m_frame || now - m_fileAnswersSince > kFileAnswersFor ||
            m_fileAnswers.size() >= kFileAnswersMax) {
            m_fileAnswers.clear();
            m_fileAnswersFrame = m_frame;
            m_fileAnswersSince = now;
        }
        std::string key(1, static_cast<char>(kind));
        key.append(name.data(), name.size());   // NULs included: refuse() names them
        if (auto it = m_fileAnswers.find(key); it != m_fileAnswers.end()) return it->second;
        std::string why = script_paths::refuse(m_fileRoot, real, name);
        m_fileAnswers.emplace(std::move(key), why);
        return why;
    }

    uint32_t assetLoadMesh(const char* cookedPath) {
        return m_assetService ? m_assetService->loadMesh(cookedPath).id : 0;
    }
    bool assetUnloadMesh(uint32_t handleId) {
        return m_assetService ? m_assetService->unloadMesh(MeshHandle{handleId}) : false;
    }
    // Load a cooked .material and get a MaterialHandle id. The returned
    // material is data-driven: its shader and parameter values came from the
    // cook, already checked against the shader's declared interface.
    uint32_t assetLoadMaterial(const char* cookedPath) {
        return m_assetService ? m_assetService->loadMaterialAsset(cookedPath).id : 0;
    }
    // Point an entity's MeshRenderer at a material. This is how a game applies
    // an authored look without the engine knowing anything about that look.
    bool entitySetMaterial(flecs::entity e, uint32_t materialId) {
        if (!live(e)) return false;
        MeshRenderer* mr = e.try_get_mut<MeshRenderer>();
        if (!mr) return false;
        mr->materialOverride = MaterialHandle{ materialId };
        changes::markChanged<MeshRenderer>(e);    // in place: declared (WO-072)
        return true;
    }

    uint32_t assetLoadTexture(const char* cookedPath) {
        return m_assetService ? m_assetService->loadTexture(cookedPath).id : 0;
    }
    bool assetUnloadTexture(uint32_t handleId) {
        return m_assetService ? m_assetService->unloadTexture(TextureHandle{handleId}) : false;
    }
    // Async variants — queue load for background worker, poll with query*()
    void assetLoadMeshAsync(const char* cookedPath) {
        if (m_assetService) m_assetService->loadMeshAsync(cookedPath);
    }
    void assetLoadTextureAsync(const char* cookedPath) {
        if (m_assetService) m_assetService->loadTextureAsync(cookedPath);
    }
    uint32_t assetQueryMesh(const char* cookedPath) const {
        return m_assetService ? m_assetService->queryMesh(cookedPath) : 0;
    }
    uint32_t assetQueryTexture(const char* cookedPath) const {
        return m_assetService ? m_assetService->queryTexture(cookedPath) : 0;
    }
    bool assetIsLoading(const char* cookedPath) const {
        return m_assetService ? m_assetService->isLoading(cookedPath) : false;
    }

    size_t assetMeshCount()     const { return m_assetService ? m_assetService->meshCount()     : 0; }
    size_t assetTextureCount()  const { return m_assetService ? m_assetService->textureCount()  : 0; }
    size_t assetMaterialCount() const { return m_assetService ? m_assetService->materialCount() : 0; }

    // ── Scenes (binary scene loading via SceneService) ────────────────
    void setSceneService(SceneService* s) { m_sceneService = s; }

    uint32_t sceneLoad(const char* cookedPath) {
        return m_sceneService ? m_sceneService->loadScene(cookedPath) : 0;
    }
    uint64_t prefabSpawn(const char* cookedPath, std::string& why) {
        if (!m_sceneService) { why = "nothing here spawns templates"; return 0; }
        return m_sceneService->spawnPrefab(cookedPath, why);
    }
    bool sceneUnload(uint32_t handle) {
        return m_sceneService ? m_sceneService->unloadScene(handle) : false;
    }
    void scenePreload(const char* cookedPath) {
        if (m_sceneService) m_sceneService->preloadScene(cookedPath);
    }
    bool sceneIsReady(const char* cookedPath) const {
        return m_sceneService ? m_sceneService->isSceneReady(cookedPath) : false;
    }
    bool sceneLoaded(uint32_t handle) const { return m_sceneService && m_sceneService->isLoaded(handle); }
    uint32_t sceneEntityCount(uint32_t handle) const {
        return m_sceneService ? m_sceneService->sceneEntityCount(handle) : 0;
    }
    uint32_t sceneActiveCount() const {
        return m_sceneService ? m_sceneService->activeSceneCount() : 0;
    }

    flecs::world* world() const { return m_world; }

private:
    flecs::world*    m_world        = nullptr;
    IPlatform*       m_platform     = nullptr; // for cursor capture
    bool             m_cursorCaptured = false;
    bool             m_cursorAsked = false;
    bool             m_cursorFromHost = false;
    dbg::DebugDraw*  m_debugDraw    = nullptr; // per-frame line collector (engineDraw*)
    double m_timeLimit = 2.0;
    IAnimService*         m_anim       = nullptr; // runtime-owned AnimService
    IPhysicsService* m_physics      = nullptr; // null until Jolt service lands
    IAudioService*   m_audio        = nullptr; // null until miniaudio lands
    nav::NavService* m_nav          = nullptr; // engine-owned; set at init
    AssetService*    m_assetService = nullptr; // null until wired from EngineContext
    SceneService*    m_sceneService = nullptr; // null until wired from EngineContext
    IPhysicsService* physicsOrWarn() {
        if (!m_physics && !m_warnedPhysics) {
            m_warnedPhysics = true;
            LOG_WARN("Script", "physics API called but no physics service is "
                     "bound — is a physics plugin attached and the simulation "
                     "running? (warning shown once)");
        }
        return m_physics;
    }
    IAudioService* audioOrWarn() {
        if (!m_audio && !m_warnedAudio) {
            m_warnedAudio = true;
            LOG_WARN("Script", "audio API called but no audio service is "
                     "bound — is an audio plugin attached and the simulation "
                     "running? (warning shown once)");
        }
        return m_audio;
    }

    // The command target for a physics verb: the entity's stable id when a
    // fixed step is bound and the entity has one, else 0 — meaning "use the
    // direct path". Warned once, for the reason charMove warns: a verb that
    // silently bypasses the record is invisible to replay.
    uint64_t commandTarget(flecs::entity e) {
        if (!m_commands) return 0;
        const EntityId* id = e.try_get<EntityId>();
        if (id && id->value) return id->value;
        if (!m_warnedCmdNoId) {
            m_warnedCmdNoId = true;
            LOG_WARN("Script", "physics call on an entity with no EntityId — "
                     "applied directly, so it will not appear in the tick's "
                     "command record and a replay will not reproduce it");
        }
        return 0;
    }

    PendingParents m_pendingParents;
    std::filesystem::path m_fileProject, m_fileAssets, m_fileRoot;   // setFileRoots; m_fileRoot: resolved(m_fileProject)
    mutable std::mutex m_fileBaseLock;                                // refuseFile: each FileKind's folder, as given and resolved
    mutable std::array<std::pair<std::filesystem::path, std::filesystem::path>, 4> m_fileBases;
    static constexpr size_t kFileAnswersMax = 4096;
    mutable std::unordered_map<std::string, std::string> m_fileAnswers;   // refuseFile, this frame's answers
    mutable uint64_t m_fileAnswersFrame = ~uint64_t(0);
    mutable std::chrono::steady_clock::time_point m_fileAnswersSince{};
    static constexpr std::chrono::milliseconds kFileAnswersFor{100};
    std::unordered_set<std::string> m_warnedFinite;
    bool m_warnedPhysics  = false;
    bool m_warnedAudio    = false;
    bool m_warnedCharNoId = false;
    bool m_warnedCmdNoId  = false;
    simcmd::Buffer* m_commands = nullptr;   // null => the direct physics path
    const simintent::Buffer* m_intentBuf = nullptr;   // null outside a session
    simintent::ActionSet*    m_actionSet = nullptr;
    std::function<void(uint64_t)> m_setLocalController;   // never a bare pointer: naming one starts its look (BUG-0148)
    WorldQueryCache<const Name> m_nameQuery;
    std::unordered_map<std::string, flecs::entity_t> m_nameIndex; // O(1) find
    flecs::entity m_nameObsSet{};     // observer entities, owned: destructed
    flecs::entity m_nameObsRemove{};  // on re-bind (see setWorld comment)
    std::shared_ptr<char> m_aliveToken = std::make_shared<char>();
    float    m_dt      = 0.0f;
    double   m_elapsed = 0.0;
    uint64_t m_frame   = 0;
    uint64_t m_simSeed = 0;
    uint32_t m_epoch   = 0;
    std::function<void(flecs::world&)> m_startScripts;
    LuaLibrary m_luaLibrary;
};
