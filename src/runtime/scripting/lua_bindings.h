#pragma once
#include <lua.hpp>
#include <flecs.h>
#include <cmath>
#include <cstring>
#include <limits>
#include "runtime/scripting/script_host.h"
#include "core/transform.h"
#include "components/name.h"
#include "scene/dynamic_schema.h"   // what a kit component's bytes mean (WO-110)

// ── LuaBindings ────────────────────────────────────────────────────────────
// Binds the ScriptHost contract into a lua_State. Every C function receives
// the ScriptHost* as upvalue 1 (shared via luaL_setfuncs), so bindings are
// installed once at VM creation while the host's world is rebound each Play.
//
// Script-facing surface:
//   entity:getTransform() -> {position={x,y,z}, rotation={x,y,z,w}, scale={x,y,z}}
//   entity:setTransform(t) / :isAlive() / :name() / :destroy()
//   entity:get("game.Health") -> {hp=100}, or nil when it has none
//   entity:set("game.Health", {hp=50})   the fields named; the others stay
//   entity:add("game.Health", {hp=50}?)  / :has(name) / :remove(name)
//   entity:setParent(other) / :clearParent()
//   entity:applyImpulse(x,y,z) / :setVelocity(x,y,z)   (no-op until physics service)
//   Input.keyDown(k) / keyPressed(k) / axis(name) / mouseDown(btn)
//   Log.info/warn/error(msg)      Time.dt()/elapsed()/frame()
//   World.find(name) / World.create(name)
//   Audio.play(path) / playAt(path,x,y,z)   (no-op until audio service)
namespace LuaBindings {

// Outside Play there is no world: a script's finalizer (__gc) can still run
// then, when the VM closes, and reached through a null world (BUG-0126).
inline ScriptHost* host(lua_State* L) {
    auto* h = static_cast<ScriptHost*>(lua_touserdata(L, lua_upvalueindex(1)));
    if (!h || !h->world()) luaL_error(L, "the game is not running");
    return h;
}
// A number the engine can use: NaN and infinity (as a float) are an error.
inline float checkFinite(lua_State* L, int idx) {
    const float v = (float)luaL_checknumber(L, idx);
    if (!std::isfinite(v) || std::fabs(v) > ScriptHost::kMaxMagnitude)
        luaL_argerror(L, idx, "not a number the engine can use (NaN, infinite, or beyond 1e9)");
    return v;
}

static const char* kEntityMT = "Engine.Entity";

// Entity userdata carries a session epoch. The Lua VM survives across
// play sessions, so a ref stashed in a global from a prior Play would
// otherwise alias a different entity now. checkEntity rejects stale refs.
struct EntityRef { uint64_t id; uint32_t epoch; };
inline void pushEntity(lua_State* L, flecs::entity e, ScriptHost* h) {
    EntityRef* p = static_cast<EntityRef*>(lua_newuserdatauv(L, sizeof(EntityRef), 0));
    p->id = (uint64_t)e.id();
    p->epoch = h->epoch();
    luaL_setmetatable(L, kEntityMT);
}
inline flecs::entity checkEntity(lua_State* L, int idx, ScriptHost* h) {
    EntityRef* p = static_cast<EntityRef*>(luaL_checkudata(L, idx, kEntityMT));
    if (p->epoch != h->epoch())
        luaL_error(L, "stale entity reference from a previous play session");
    return h->world()->entity((flecs::entity_t)p->id);
}

// The entity must still exist: flecs aborts on questions about a dead one.
inline flecs::entity checkLive(lua_State* L, int idx, ScriptHost* h) {
    flecs::entity e = checkEntity(L, idx, h);
    if (!h->live(e)) luaL_error(L, "the entity no longer exists (it was destroyed)");
    return e;
}

// ── Transform marshalling ───────────────────────────────────────────────
inline void pushVec3(lua_State* L, float x, float y, float z) {
    lua_createtable(L, 0, 3);
    lua_pushnumber(L, x); lua_setfield(L, -2, "x");
    lua_pushnumber(L, y); lua_setfield(L, -2, "y");
    lua_pushnumber(L, z); lua_setfield(L, -2, "z");
}
inline void pushTransform(lua_State* L, const Transform& t) {
    lua_createtable(L, 0, 3);
    pushVec3(L, t.position.x, t.position.y, t.position.z); lua_setfield(L, -2, "position");
    lua_createtable(L, 0, 4);
    lua_pushnumber(L, t.rotation.x); lua_setfield(L, -2, "x");
    lua_pushnumber(L, t.rotation.y); lua_setfield(L, -2, "y");
    lua_pushnumber(L, t.rotation.z); lua_setfield(L, -2, "z");
    lua_pushnumber(L, t.rotation.w); lua_setfield(L, -2, "w");
    lua_setfield(L, -2, "rotation");
    pushVec3(L, t.scale.x, t.scale.y, t.scale.z); lua_setfield(L, -2, "scale");
}
inline float fieldNum(lua_State* L, int tbl, const char* k, float def) {
    lua_getfield(L, tbl, k);
    float v = lua_isnumber(L, -1) ? (float)lua_tonumber(L, -1) : def;
    if (!std::isfinite(v) || std::fabs(v) > ScriptHost::kMaxMagnitude)
        luaL_error(L, "'%s' is not a number the engine can use (NaN, infinite, or beyond 1e9)", k);
    lua_pop(L, 1);
    return v;
}
inline Transform readTransform(lua_State* L, int idx) {
    idx = lua_absindex(L, idx);
    Transform t{}; t.position = {0,0,0}; t.rotation = {0,0,0,1}; t.scale = {1,1,1};
    luaL_checktype(L, idx, LUA_TTABLE);
    if (lua_getfield(L, idx, "position") == LUA_TTABLE) {
        int p = lua_absindex(L, -1);
        t.position = { fieldNum(L,p,"x",0), fieldNum(L,p,"y",0), fieldNum(L,p,"z",0) };
    } lua_pop(L, 1);
    if (lua_getfield(L, idx, "rotation") == LUA_TTABLE) {
        int r = lua_absindex(L, -1);
        t.rotation = { fieldNum(L,r,"x",0), fieldNum(L,r,"y",0), fieldNum(L,r,"z",0), fieldNum(L,r,"w",1) };
    } lua_pop(L, 1);
    if (lua_getfield(L, idx, "scale") == LUA_TTABLE) {
        int s = lua_absindex(L, -1);
        t.scale = { fieldNum(L,s,"x",1), fieldNum(L,s,"y",1), fieldNum(L,s,"z",1) };
    } lua_pop(L, 1);
    return t;
}

// ── Entity methods ──────────────────────────────────────────────────────
inline int e_getTransform(lua_State* L) {
    ScriptHost* h = host(L); flecs::entity e = checkEntity(L, 1, h);
    Transform t; if (!h->getTransform(e, t)) { lua_pushnil(L); return 1; }
    pushTransform(L, t); return 1;
}
inline int e_setTransform(lua_State* L) {
    ScriptHost* h = host(L); flecs::entity e = checkEntity(L, 1, h);
    h->setTransform(e, readTransform(L, 2)); return 0;
}
inline int e_isAlive(lua_State* L) {
    ScriptHost* h = host(L); lua_pushboolean(L, h->isAlive(checkEntity(L, 1, h))); return 1;
}
inline int e_name(lua_State* L) {
    ScriptHost* h = host(L); flecs::entity e = checkLive(L, 1, h);
    const Name* n = e.try_get<Name>(); lua_pushstring(L, n ? n->value.c_str() : ""); return 1;
}
inline int e_destroy(lua_State* L) {
    ScriptHost* h = host(L); h->destroy(checkEntity(L, 1, h)); return 0;
}
inline int e_setParent(lua_State* L) {
    ScriptHost* h = host(L); h->setParent(checkEntity(L,1,h), checkEntity(L,2,h)); return 0;
}
inline int e_clearParent(lua_State* L) {
    ScriptHost* h = host(L); h->clearParent(checkEntity(L,1,h)); return 0;
}
inline int e_applyImpulse(lua_State* L) {
    ScriptHost* h = host(L); flecs::entity e = checkLive(L,1,h);
    h->applyImpulse(e, checkFinite(L,2), checkFinite(L,3), checkFinite(L,4));
    return 0;
}
inline int e_setVelocity(lua_State* L) {
    ScriptHost* h = host(L); flecs::entity e = checkLive(L,1,h);
    h->setVelocity(e, checkFinite(L,2), checkFinite(L,3), checkFinite(L,4));
    return 0;
}
// Moving a physics-owned entity by writing its transform does nothing — the
// physics write-back overwrites it. This is the call that works.
inline int e_teleport(lua_State* L) {
    ScriptHost* h = host(L); flecs::entity e = checkLive(L,1,h);
    h->teleport(e, checkFinite(L,2), checkFinite(L,3),
                   checkFinite(L,4));
    return 0;
}
// ── Intents: what a script should read instead of the device ────────────
// e:intent() -> { moveX, moveY, lookDx, lookDy, held, pressed, released } or
// nil. e:intentDown(name) / e:intentPressed(name) test one declared action.
// Code reading these replays; code reading input.* reads the live device.
inline int e_intent(lua_State* L) {
    ScriptHost* h = host(L); flecs::entity e = checkLive(L,1,h);
    const simintent::Intent* in = h->intentFor(e);
    if (!in) { lua_pushnil(L); return 1; }
    lua_createtable(L, 0, 7);
    lua_pushnumber(L, in->moveX);  lua_setfield(L, -2, "moveX");
    lua_pushnumber(L, in->moveY);  lua_setfield(L, -2, "moveY");
    lua_pushnumber(L, in->lookDx); lua_setfield(L, -2, "lookDx");
    lua_pushnumber(L, in->lookDy); lua_setfield(L, -2, "lookDy");
    lua_pushinteger(L, (lua_Integer)in->held);     lua_setfield(L, -2, "held");
    lua_pushinteger(L, (lua_Integer)in->pressed);  lua_setfield(L, -2, "pressed");
    lua_pushinteger(L, (lua_Integer)in->released); lua_setfield(L, -2, "released");
    return 1;
}
inline int intentBitTest(lua_State* L, bool pressed) {
    ScriptHost* h = host(L); flecs::entity e = checkLive(L,1,h);
    const int32_t bit = h->intentActionBit(luaL_checkstring(L,2));
    const simintent::Intent* in = h->intentFor(e);
    const uint32_t bits = in ? (pressed ? in->pressed : in->held) : 0u;
    lua_pushboolean(L, bit >= 0 && ((bits >> bit) & 1u));
    return 1;
}
inline int e_intentDown(lua_State* L)    { return intentBitTest(L, false); }
inline int e_intentPressed(lua_State* L) { return intentBitTest(L, true); }
// ── Input / Log / Time / World / Audio ──────────────────────────────────
inline int e_move(lua_State* L) {
    ScriptHost* h = host(L); flecs::entity e = checkLive(L,1,h);
    h->charMove(e, checkFinite(L,2), checkFinite(L,3));
    return 0;
}
inline int e_jump(lua_State* L) {
    ScriptHost* h = host(L); flecs::entity e = checkLive(L,1,h);
    h->charJump(e, lua_isnoneornil(L,2) ? 5.0f : checkFinite(L,2));
    return 0;
}
inline int e_isGrounded(lua_State* L) {
    ScriptHost* h = host(L); flecs::entity e = checkLive(L,1,h);
    lua_pushboolean(L, h->charGrounded(e)); return 1;
}

inline int in_keyDown(lua_State* L)    { lua_pushboolean(L, host(L)->keyDown(luaL_checkstring(L,1))); return 1; }
inline int in_keyPressed(lua_State* L) { lua_pushboolean(L, host(L)->keyPressed(luaL_checkstring(L,1))); return 1; }
inline int in_axis(lua_State* L)       { lua_pushnumber(L, host(L)->axis(luaL_checkstring(L,1))); return 1; }
inline int in_mouseDown(lua_State* L)  { lua_pushboolean(L, host(L)->mouseDown((int)luaL_checkinteger(L,1))); return 1; }
inline int in_mouseDelta(lua_State* L) { float dx,dy; host(L)->mouseDelta(dx,dy); lua_pushnumber(L,dx); lua_pushnumber(L,dy); return 2; }
// Input.declareAction(name) -> its intent bit, or -1 outside a session. What
// e:intentDown / e:intentPressed test against — without it a Lua-only game had
// no way to give an action a bit. Call from onStart: a take captures the list
// then, and a later declaration is warned about (runtime_sim.cpp, takeTick).
inline int in_declareAction(lua_State* L) {
    lua_pushinteger(L, host(L)->intentDeclareAction(luaL_checkstring(L,1)));
    return 1;
}

inline int log_info(lua_State* L)  { host(L)->logInfo (luaL_checkstring(L,1)); return 0; }
inline int log_warn(lua_State* L)  { host(L)->logWarn (luaL_checkstring(L,1)); return 0; }
inline int log_error(lua_State* L) { host(L)->logError(luaL_checkstring(L,1)); return 0; }

inline int time_dt(lua_State* L)      { lua_pushnumber(L, host(L)->dt()); return 1; }
inline int time_elapsed(lua_State* L) { lua_pushnumber(L, host(L)->elapsed()); return 1; }
inline int time_frame(lua_State* L)   { lua_pushinteger(L, (lua_Integer)host(L)->frame()); return 1; }

inline int world_find(lua_State* L) {
    ScriptHost* h = host(L); flecs::entity e = h->find(luaL_checkstring(L,1));
    if (e.id() != 0 && e.is_alive()) pushEntity(L, e, h); else lua_pushnil(L); return 1;
}
inline int world_create(lua_State* L) {
    ScriptHost* h = host(L);
    const char* name = luaL_checkstring(L, 1);
    if (const char* why = h->badName(name)) return luaL_error(L, "World.create: %s", why);
    pushEntity(L, h->create(name), h); return 1;
}

// A file a script names: below the project, so no absolute path, no drive or
// scheme, and no "..". /dev/stdin blocked the game for ever (BUG-0130).
// A file the script may make the engine open: inside the project, an
// ordinary file, never a device (script_paths.h, WO-108).
// The reason is pushed, and its std::string gone, before luaL_argerror jumps:
// a std::string alive across it was never freed, one per refusal (BUG-0232).
inline bool refusedPath(lua_State* L, ScriptHost::FileKind kind, std::string_view p) {
    const std::string why = host(L)->refuseFile(kind, p);
    if (why.empty()) return false;
    lua_pushlstring(L, why.data(), why.size());
    return true;
}
inline const char* checkPath(lua_State* L, int arg, ScriptHost::FileKind kind) {
    size_t n = 0;
    const char* p = luaL_checklstring(L, arg, &n);
    if (refusedPath(L, kind, std::string_view(p, n))) luaL_argerror(L, arg, lua_tostring(L, -1));
    return p;
}

inline int audio_play(lua_State* L)   { lua_pushinteger(L, (lua_Integer)host(L)->playSound(checkPath(L, 1, ScriptHost::FileKind::Audio))); return 1; }
inline int audio_playAt(lua_State* L) {
    lua_pushinteger(L, (lua_Integer)host(L)->playSoundAt(checkPath(L, 1, ScriptHost::FileKind::Audio),
        (float)luaL_checknumber(L,2), (float)luaL_checknumber(L,3), (float)luaL_checknumber(L,4))); return 1;
}

// Physics.raycast(origin{x,y,z}, dir{x,y,z}, maxDist?) ->
//   { hit, distance, point{x,y,z}, normal{x,y,z}, entity }
inline int phys_raycast(lua_State* L) {
    ScriptHost* h = host(L);
    luaL_checktype(L, 1, LUA_TTABLE);
    luaL_checktype(L, 2, LUA_TTABLE);
    int o = lua_absindex(L,1), d = lua_absindex(L,2);
    float ox=fieldNum(L,o,"x",0), oy=fieldNum(L,o,"y",0), oz=fieldNum(L,o,"z",0);
    float dx=fieldNum(L,d,"x",0), dy=fieldNum(L,d,"y",0), dz=fieldNum(L,d,"z",0);
    // Finite, as the origin and direction are (BUG-0128): an infinite or NaN
    // length reached Jolt and missed without a word (BUG-0168).
    float maxDist = lua_isnoneornil(L,3) ? 1000.0f : checkFinite(L,3);
    RaycastHit r = h->raycast(ox,oy,oz,dx,dy,dz,maxDist);
    lua_createtable(L, 0, 5);
    lua_pushboolean(L, r.hit); lua_setfield(L, -2, "hit");
    if (r.hit) {
        lua_pushnumber(L, r.distance);                       lua_setfield(L, -2, "distance");
        pushVec3(L, r.point[0],  r.point[1],  r.point[2]);   lua_setfield(L, -2, "point");
        pushVec3(L, r.normal[0], r.normal[1], r.normal[2]);  lua_setfield(L, -2, "normal");
        if (r.entity) pushEntity(L, h->world()->entity((flecs::entity_t)r.entity), h);
        else          lua_pushnil(L);
        lua_setfield(L, -2, "entity");
    }
    return 1;
}

// ── Assets ──────────────────────────────────────────────────────────────
// Flat integer handles (0 = invalid). Scripts manage asset lifetimes
// explicitly: load in onStart / preload, unload when done.
inline int assets_loadMesh(lua_State* L) {
    lua_pushinteger(L, (lua_Integer)host(L)->assetLoadMesh(checkPath(L, 1, ScriptHost::FileKind::Cooked)));
    return 1;
}
inline int assets_unloadMesh(lua_State* L) {
    lua_pushboolean(L, host(L)->assetUnloadMesh((uint32_t)luaL_checkinteger(L, 1)));
    return 1;
}
inline int assets_loadTexture(lua_State* L) {
    lua_pushinteger(L, (lua_Integer)host(L)->assetLoadTexture(checkPath(L, 1, ScriptHost::FileKind::Cooked)));
    return 1;
}
inline int assets_unloadTexture(lua_State* L) {
    lua_pushboolean(L, host(L)->assetUnloadTexture((uint32_t)luaL_checkinteger(L, 1)));
    return 1;
}
inline int assets_unloadMaterial(lua_State* L) {
    lua_pushboolean(L, host(L)->assetUnloadMaterial((uint32_t)luaL_checkinteger(L, 1)));
    return 1;
}
// Async: queue load, returns immediately
inline int assets_loadMeshAsync(lua_State* L) {
    host(L)->assetLoadMeshAsync(checkPath(L, 1, ScriptHost::FileKind::Cooked)); return 0;
}
inline int assets_loadTextureAsync(lua_State* L) {
    host(L)->assetLoadTextureAsync(checkPath(L, 1, ScriptHost::FileKind::Cooked)); return 0;
}
// Async: poll for completion — returns handle (>0) or 0 if still pending
inline int assets_queryMesh(lua_State* L) {
    lua_pushinteger(L, (lua_Integer)host(L)->assetQueryMesh(checkPath(L, 1, ScriptHost::FileKind::Cooked)));
    return 1;
}
inline int assets_queryTexture(lua_State* L) {
    lua_pushinteger(L, (lua_Integer)host(L)->assetQueryTexture(checkPath(L, 1, ScriptHost::FileKind::Cooked)));
    return 1;
}
inline int assets_isLoading(lua_State* L) {
    lua_pushboolean(L, host(L)->assetIsLoading(checkPath(L, 1, ScriptHost::FileKind::Cooked))); return 1;
}
inline int assets_meshCount(lua_State* L) {
    lua_pushinteger(L, (lua_Integer)host(L)->assetMeshCount()); return 1;
}
inline int assets_textureCount(lua_State* L) {
    lua_pushinteger(L, (lua_Integer)host(L)->assetTextureCount()); return 1;
}
inline int assets_materialCount(lua_State* L) {
    lua_pushinteger(L, (lua_Integer)host(L)->assetMaterialCount()); return 1;
}

// ── Scenes ─────────────────────────────────────────────────────────────
// Binary scene loading via SceneService. Scenes are loaded from cooked
// .scene files and return a handle for tracking/unloading.
inline int scene_load(lua_State* L) {
    lua_pushinteger(L, (lua_Integer)host(L)->sceneLoad(checkPath(L, 1, ScriptHost::FileKind::Scene)));
    return 1;
}
inline int scene_unload(lua_State* L) {
    lua_pushboolean(L, host(L)->sceneUnload((uint32_t)luaL_checkinteger(L, 1)));
    return 1;
}
inline int scene_preload(lua_State* L) {
    host(L)->scenePreload(checkPath(L, 1, ScriptHost::FileKind::Scene)); return 0;
}
inline int scene_isReady(lua_State* L) {
    lua_pushboolean(L, host(L)->sceneIsReady(checkPath(L, 1, ScriptHost::FileKind::Scene))); return 1;
}
inline int scene_entityCount(lua_State* L) {
    lua_pushinteger(L, (lua_Integer)host(L)->sceneEntityCount(
        (uint32_t)luaL_checkinteger(L, 1)));
    return 1;
}
inline int scene_activeCount(lua_State* L) {
    lua_pushinteger(L, (lua_Integer)host(L)->sceneActiveCount()); return 1;
}

// ── Components a kit or a program registered (WO-110) ─────────────────────
// By name, through the component's own field list. A misspelt component or
// field, or a value its field cannot hold, is a Lua error and changes nothing.
// No C++ object lives across a Lua error here: Lua's errors are longjmps.
inline const EntitySerde::DynamicLayout* checkLayout(lua_State* L, int arg, ScriptHost* h) {
    const char* name = luaL_checkstring(L, arg);
    const EntitySerde::DynamicLayout* d = EntitySerde::dynamicLayoutIn(*h->world(), name);
    if (!d) luaL_error(L, "no component is called '%s' (is its kit loaded?)", name);
    return d;
}
inline flecs::entity checkOwn(lua_State* L, ScriptHost* h) {
    flecs::entity e = checkLive(L, 1, h);
    if (ScriptHost::isEngineEntity(e)) luaL_error(L, "the entity is the engine's own");
    return e;
}
inline const char* const* axisNames() { static const char* const k[] = {"x", "y", "z", "w"}; return k; }

template <class T> T loadAs(const uint8_t* p) { T v; std::memcpy(&v, p, sizeof v); return v; }

// One value of a field (not an array, not a string).
inline void pushValue(lua_State* L, uint32_t type, const uint8_t* p, ScriptHost* h) {
    namespace dyn = EntitySerde::dyn;
    switch (type) {
        case dyn::Bool32: lua_pushboolean(L, loadAs<uint32_t>(p) != 0); return;
        case dyn::I8:  lua_pushinteger(L, loadAs<int8_t>(p)); return;
        case dyn::U8:  lua_pushinteger(L, loadAs<uint8_t>(p)); return;
        case dyn::I16: lua_pushinteger(L, loadAs<int16_t>(p)); return;
        case dyn::U16: lua_pushinteger(L, loadAs<uint16_t>(p)); return;
        case dyn::I32: lua_pushinteger(L, loadAs<int32_t>(p)); return;
        case dyn::U32: lua_pushinteger(L, loadAs<uint32_t>(p)); return;
        case dyn::I64: case dyn::U64: lua_pushinteger(L, (lua_Integer)loadAs<int64_t>(p)); return;
        case dyn::F32: lua_pushnumber(L, loadAs<float>(p)); return;
        case dyn::F64: lua_pushnumber(L, loadAs<double>(p)); return;
        case dyn::Entity: {
            const uint64_t id = loadAs<uint64_t>(p);
            if (id && ecs_is_valid(h->world()->c_ptr(), id)) pushEntity(L, h->world()->entity(id), h);
            else lua_pushnil(L);
            return;
        }
        case dyn::Vec2: case dyn::Vec3: case dyn::Vec4: case dyn::Quat: {
            const uint32_t n = EntitySerde::dyn::floatsOf(type);
            lua_createtable(L, 0, (int)n);
            for (uint32_t i = 0; i < n; ++i) { lua_pushnumber(L, loadAs<float>(p + 4 * i)); lua_setfield(L, -2, axisNames()[i]); }
            return;
        }
        case dyn::Mat4:
            lua_createtable(L, 16, 0);
            for (int i = 0; i < 16; ++i) { lua_pushnumber(L, loadAs<float>(p + 4 * i)); lua_rawseti(L, -2, i + 1); }
            return;
        default: lua_pushnil(L); return;   // a blob: not readable from Lua
    }
}
inline void pushField(lua_State* L, const EntitySerde::DynamicField& f, const uint8_t* p, ScriptHost* h) {
    if (f.type == EntitySerde::dyn::FixedString) {
        const void* end = std::memchr(p, 0, f.count);
        lua_pushlstring(L, reinterpret_cast<const char*>(p), end ? (size_t)((const uint8_t*)end - p) : f.count);
        return;
    }
    if (f.count <= 1) { pushValue(L, f.type, p, h); return; }
    luaL_checkstack(L, 8, nullptr);
    const uint32_t one = EntitySerde::dyn::valueSize(f.type);
    lua_createtable(L, (int)f.count, 0);
    for (uint32_t i = 0; i < f.count; ++i) { pushValue(L, f.type, p + (size_t)one * i, h); lua_rawseti(L, -2, (lua_Integer)i + 1); }
}

// The float on top, popped.
inline float takeFloat(lua_State* L, const char* field) {
    if (lua_type(L, -1) != LUA_TNUMBER) luaL_error(L, "'%s' needs a number", field);
    const float v = (float)lua_tonumber(L, -1);
    if (!std::isfinite(v) || std::fabs(v) > ScriptHost::kMaxMagnitude)
        luaL_error(L, "'%s' is not a number the engine can use (NaN, infinite, or beyond 1e9)", field);
    lua_pop(L, 1);
    return v;
}
template <class T> void storeInt(lua_State* L, const char* field, uint8_t* p) {
    int ok = 0;
    const lua_Integer v = lua_type(L, -1) == LUA_TNUMBER ? lua_tointegerx(L, -1, &ok) : 0;
    if (!ok) luaL_error(L, "'%s' needs a whole number", field);
    if constexpr (sizeof(T) < 8)
        if (v < (lua_Integer)std::numeric_limits<T>::min() || v > (lua_Integer)std::numeric_limits<T>::max())
            luaL_error(L, "'%s' cannot hold %I", field, (LUAI_UACINT)v);
    const T t = (T)v;
    std::memcpy(p, &t, sizeof t);
}
// The value on top, into p. Tables are read raw: no script code runs here.
inline void storeValue(lua_State* L, uint32_t type, const char* field, uint8_t* p, ScriptHost* h) {
    namespace dyn = EntitySerde::dyn;
    switch (type) {
        case dyn::Bool32: {
            if (!lua_isboolean(L, -1)) luaL_error(L, "'%s' needs true or false", field);
            const uint32_t v = lua_toboolean(L, -1) ? 1 : 0; std::memcpy(p, &v, 4); return;
        }
        case dyn::I8:  storeInt<int8_t>(L, field, p); return;
        case dyn::U8:  storeInt<uint8_t>(L, field, p); return;
        case dyn::I16: storeInt<int16_t>(L, field, p); return;
        case dyn::U16: storeInt<uint16_t>(L, field, p); return;
        case dyn::I32: storeInt<int32_t>(L, field, p); return;
        case dyn::U32: storeInt<uint32_t>(L, field, p); return;
        case dyn::I64: storeInt<int64_t>(L, field, p); return;
        case dyn::U64: storeInt<uint64_t>(L, field, p); return;
        case dyn::F32: { lua_pushvalue(L, -1); const float v = takeFloat(L, field); std::memcpy(p, &v, 4); return; }
        case dyn::F64: {
            if (lua_type(L, -1) != LUA_TNUMBER) luaL_error(L, "'%s' needs a number", field);
            const double v = lua_tonumber(L, -1);
            if (!std::isfinite(v)) luaL_error(L, "'%s' is not a number the engine can use (NaN or infinite)", field);
            std::memcpy(p, &v, 8); return;
        }
        case dyn::Entity: {
            uint64_t id = 0;
            if (lua_type(L, -1) == LUA_TUSERDATA) id = checkLive(L, lua_absindex(L, -1), h).id();
            else if (!(lua_isboolean(L, -1) && !lua_toboolean(L, -1)))
                luaL_error(L, "'%s' needs an entity, or false for none", field);
            std::memcpy(p, &id, 8); return;
        }
        case dyn::Vec2: case dyn::Vec3: case dyn::Vec4: case dyn::Quat: {
            if (!lua_istable(L, -1)) luaL_error(L, "'%s' needs a table with x, y...", field);
            for (uint32_t i = 0; i < dyn::floatsOf(type); ++i) {
                lua_pushstring(L, axisNames()[i]);
                if (lua_rawget(L, -2) == LUA_TNIL) { lua_pop(L, 1); continue; }   // left as it was
                const float v = takeFloat(L, field); std::memcpy(p + 4 * i, &v, 4);
            }
            return;
        }
        case dyn::Mat4:
            if (!lua_istable(L, -1) || lua_rawlen(L, -1) != 16) luaL_error(L, "'%s' needs a list of 16 numbers", field);
            for (int i = 0; i < 16; ++i) { lua_rawgeti(L, -1, i + 1); const float v = takeFloat(L, field); std::memcpy(p + 4 * i, &v, 4); }
            return;
        default: luaL_error(L, "'%s' cannot be written from Lua", field);
    }
}
// Every field the table at `arg` names, into bytes.
inline void storeTable(lua_State* L, int arg, const EntitySerde::DynamicLayout& d, uint8_t* bytes, ScriptHost* h) {
    luaL_checktype(L, arg, LUA_TTABLE);
    luaL_checkstack(L, 12, nullptr);
    lua_pushnil(L);
    while (lua_next(L, arg)) {
        const char* key = lua_type(L, -2) == LUA_TSTRING ? lua_tostring(L, -2) : nullptr;
        const EntitySerde::DynamicField* f = nullptr;
        if (key) for (const auto& c : d.fields) if (c.name == key) { f = &c; break; }
        if (!f) luaL_error(L, "%s has no field '%s'", d.name.c_str(), key ? key : luaL_typename(L, -2));
        uint8_t* p = bytes + f->offset;
        if (f->type == EntitySerde::dyn::FixedString) {
            size_t n = 0;
            const char* s = lua_type(L, -1) == LUA_TSTRING ? lua_tolstring(L, -1, &n) : nullptr;
            if (!s) luaL_error(L, "'%s' needs text", key);
            if (n >= f->count || std::memchr(s, 0, n)) luaL_error(L, "'%s' holds at most %d bytes of text", key, (int)f->count - 1);
            std::memset(p, 0, f->count);
            std::memcpy(p, s, n);
        } else if (f->count <= 1) {
            storeValue(L, f->type, key, p, h);
        } else {
            if (!lua_istable(L, -1) || lua_rawlen(L, -1) > f->count)
                luaL_error(L, "'%s' needs a list of at most %d values", key, (int)f->count);
            const uint32_t one = EntitySerde::dyn::valueSize(f->type);
            for (uint32_t i = 0; i < f->count; ++i) {
                if (lua_rawgeti(L, -1, (lua_Integer)i + 1) != LUA_TNIL) storeValue(L, f->type, key, p + (size_t)one * i, h);
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1);
    }
}
inline int e_has(lua_State* L) {
    ScriptHost* h = host(L); flecs::entity e = checkLive(L, 1, h);
    lua_pushboolean(L, ecs_has_id(h->world()->c_ptr(), e.id(), checkLayout(L, 2, h)->id)); return 1;
}
inline int e_get(lua_State* L) {
    ScriptHost* h = host(L); flecs::entity e = checkLive(L, 1, h);
    const EntitySerde::DynamicLayout* d = checkLayout(L, 2, h);
    const void* p = ecs_get_id(h->world()->c_ptr(), e.id(), d->id);
    if (!p) { lua_pushnil(L); return 1; }
    uint8_t* copy = static_cast<uint8_t*>(lua_newuserdatauv(L, d->size, 0));
    std::memcpy(copy, p, d->size);
    lua_createtable(L, 0, (int)d->fields.size());
    for (const auto& f : d->fields) { pushField(L, f, copy + f.offset, h); lua_setfield(L, -2, f.name.c_str()); }
    return 1;
}
inline int e_set(lua_State* L) {
    ScriptHost* h = host(L); flecs::entity e = checkOwn(L, h);
    const EntitySerde::DynamicLayout* d = checkLayout(L, 2, h);
    ecs_world_t* w = h->world()->c_ptr();
    const void* p = ecs_get_id(w, e.id(), d->id);
    if (!p) return luaL_error(L, "the entity has no %s (add it first)", d->name.c_str());
    uint8_t* bytes = static_cast<uint8_t*>(lua_newuserdatauv(L, d->size, 0));
    std::memcpy(bytes, p, d->size);
    storeTable(L, 3, *d, bytes, h);
    // In place, so a get later in the same call sees it; modified tells the rest.
    void* m = ecs_get_mut_id(w, e.id(), d->id);
    if (!m) return luaL_error(L, "the entity has no %s (add it first)", d->name.c_str());
    std::memcpy(m, bytes, d->size);
    ecs_modified_id(w, e.id(), d->id);
    return 0;
}
// Takes effect when the scripts' turn ends, like create and destroy.
inline int e_add(lua_State* L) {
    ScriptHost* h = host(L); flecs::entity e = checkOwn(L, h);
    const EntitySerde::DynamicLayout* d = checkLayout(L, 2, h);
    if (ecs_has_id(h->world()->c_ptr(), e.id(), d->id)) return luaL_error(L, "the entity already has %s", d->name.c_str());
    uint8_t* bytes = static_cast<uint8_t*>(lua_newuserdatauv(L, d->size, 0));
    std::memcpy(bytes, d->defaults.data(), d->size);
    if (!lua_isnoneornil(L, 3)) storeTable(L, 3, *d, bytes, h);
    ecs_set_id(h->world()->c_ptr(), e.id(), d->id, d->size, bytes);
    return 0;
}
inline int e_remove(lua_State* L) {
    ScriptHost* h = host(L); flecs::entity e = checkOwn(L, h);
    ecs_remove_id(h->world()->c_ptr(), e.id(), checkLayout(L, 2, h)->id);
    return 0;
}

// ── install ──────────────────────────────────────────────────────────────
inline void install(lua_State* L, ScriptHost* h) {
    // Entity metatable. The methods are a table of their own behind __index,
    // and the metatable is locked (__metatable): with the methods in the
    // metatable itself, `self.entity.__index` handed any script the table
    // every entity shares, and one script could replace another's methods
    // (WO-108).
    luaL_newmetatable(L, kEntityMT);
    lua_pushliteral(L, "locked");
    lua_setfield(L, -2, "__metatable");
    lua_newtable(L);   // the methods
    static const luaL_Reg kEntity[] = {
        {"getTransform", e_getTransform}, {"setTransform", e_setTransform},
        {"get", e_get}, {"set", e_set}, {"add", e_add}, {"has", e_has}, {"remove", e_remove},
        {"isAlive", e_isAlive}, {"name", e_name}, {"destroy", e_destroy},
        {"setParent", e_setParent}, {"clearParent", e_clearParent},
        {"applyImpulse", e_applyImpulse}, {"setVelocity", e_setVelocity},
        {"teleport", e_teleport},
        {"intent", e_intent}, {"intentDown", e_intentDown},
        {"intentPressed", e_intentPressed},
        {"move", e_move}, {"jump", e_jump}, {"isGrounded", e_isGrounded},
        {nullptr, nullptr}
    };
    lua_pushlightuserdata(L, h);
    luaL_setfuncs(L, kEntity, 1);
    lua_setfield(L, -2, "__index");
    lua_pop(L, 1); // metatable

    auto table = [&](const char* gname, const luaL_Reg* fns) {
        lua_newtable(L);
        lua_pushlightuserdata(L, h);
        luaL_setfuncs(L, fns, 1);
        lua_setglobal(L, gname);
    };
    static const luaL_Reg kInput[] = {{"keyDown",in_keyDown},{"keyPressed",in_keyPressed},
        {"axis",in_axis},{"mouseDown",in_mouseDown},{"mouseDelta",in_mouseDelta},
        {"declareAction",in_declareAction},{nullptr,nullptr}};
    static const luaL_Reg kLog[]   = {{"info",log_info},{"warn",log_warn},{"error",log_error},{nullptr,nullptr}};
    static const luaL_Reg kTime[]  = {{"dt",time_dt},{"elapsed",time_elapsed},{"frame",time_frame},{nullptr,nullptr}};
    static const luaL_Reg kWorld[] = {{"find",world_find},{"create",world_create},{nullptr,nullptr}};
    static const luaL_Reg kAudio[] = {{"play",audio_play},{"playAt",audio_playAt},{nullptr,nullptr}};
    static const luaL_Reg kPhysics[] = {{"raycast",phys_raycast},{nullptr,nullptr}};
    static const luaL_Reg kAssets[] = {
        {"loadMesh",assets_loadMesh},{"unloadMesh",assets_unloadMesh},
        {"loadTexture",assets_loadTexture},{"unloadTexture",assets_unloadTexture},
        {"unloadMaterial",assets_unloadMaterial},
        {"loadMeshAsync",assets_loadMeshAsync},
        {"loadTextureAsync",assets_loadTextureAsync},
        {"queryMesh",assets_queryMesh},{"queryTexture",assets_queryTexture},
        {"isLoading",assets_isLoading},
        {"meshCount",assets_meshCount},{"textureCount",assets_textureCount},
        {"materialCount",assets_materialCount},
        {nullptr,nullptr}
    };
    static const luaL_Reg kScene[] = {
        {"load",scene_load},{"unload",scene_unload},
        {"preload",scene_preload},{"isReady",scene_isReady},
        {"entityCount",scene_entityCount},{"activeCount",scene_activeCount},
        {nullptr,nullptr}
    };
    table("Input", kInput); table("Log", kLog); table("Time", kTime);
    table("World", kWorld); table("Audio", kAudio); table("Physics", kPhysics);
    table("Assets", kAssets); table("Scene", kScene);
}

} // namespace LuaBindings
