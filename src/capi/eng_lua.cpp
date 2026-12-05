// ── eng_lua — the C API in every game script, as `eng` (DR-0028) ─────────────
//
// One API for every language: Lua reaches the engine through the same eng*
// functions a C kit, a C++ program or Python does, named the same
// (engCreateEntity is eng.createEntity) with the same rules. Most wrappers are
// generated from the headers (eng_lua.gen.inc, scripts/gen_lua_eng.py); this
// file holds what is shared and the calls whose shapes Lua cannot take as they
// are (ENG_LUA_MANUAL). The generator names every function that is neither,
// with the reason, so nothing in include/eng is out of a script's reach by
// accident.
//
// The sandbox stays. A script is given its world and its engine and never
// holds either: the program's lifecycle, other threads and raw pointers are
// excluded. A path a script names is checked like every script path
// (script_paths.h). What the engine keeps (components, systems) the C API
// refuses to change or destroy, for a script as for a kit (BUG-0134).
//
// The world is taken at a script's first eng call in a Play, not before (an
// empty game costs nothing), and let go when the Play stops, with every query
// a script made. Lua's errors are longjmps: no C++ object with a destructor is
// alive across a call that can raise one.
#include <eng/engine.h>

#include "capi/eng_internal.h"
#include "core/logger.h"
#include "runtime/runtime.h"
#include "runtime/scripting/lua_bindings.h"
#include "runtime/scripting/script_host.h"
#include "scene/dynamic_schema.h"

#include <lua.hpp>

#include <cstring>
#include <memory>

// Marks a C API function bound by hand below; scripts/gen_lua_eng.py checks
// that every function it lists as MANUAL has one.
#define ENG_LUA_MANUAL(fn)

namespace luaeng {

// One per ScriptHost, owned by it (ScriptHost::LuaLibrary::state).
struct State {
    EngineRuntime* rt = nullptr;
    ScriptHost* host = nullptr;
    EngEngine* engine = nullptr;           // engInternalHostCModules gives it
    EngWorld* world = nullptr;             // held from the first call of a Play to its stop
    const flecs::world* bound = nullptr;
    uint32_t epoch = 0;
};

State* state(lua_State* L) { return static_cast<State*>(lua_touserdata(L, lua_upvalueindex(1))); }

void release(State* s) {
    if (!s->world) return;
    engInternalDropOwned(s->world, s);   // the queries scripts made
    engInternalReleaseKitWorld(s->world);
    s->world = nullptr;
    s->bound = nullptr;
}

// The script's world, taken at the first call of a Play. Raises outside Play.
EngWorld* world(lua_State* L) {
    State* s = state(L);
    flecs::world* fw = s->host->world();
    if (!fw) luaL_error(L, "eng: the game is not running");
    if (s->world && (s->bound != fw || s->epoch != s->host->epoch())) release(s);
    if (!s->world) {
        // Scripts run in a deferred scope (their spawns wait for its end), but
        // the C API's bookkeeping is set and read back at once: not deferred.
        const bool deferred = ecs_is_deferred(fw->c_ptr());
        if (deferred) ecs_defer_suspend(fw->c_ptr());
        s->world = engInternalAcquireKitWorld(s->rt, *fw);
        if (deferred) ecs_defer_resume(fw->c_ptr());
        if (s->engine) engInternalSetWorldHost(s->world, s->engine);
        s->bound = fw;
        s->epoch = s->host->epoch();
    }
    return s->world;
}

// The engine a script's world is in: the program's, or the editor's stand-in.
EngEngine* engine(lua_State* L) {
    State* s = state(L);
    (void)world(L);
    if (!s->engine) luaL_error(L, "eng: this host gives scripts no engine (window and monitor calls)");
    return s->engine;
}

// nil, the reason, the code: what every failed EngResult returns.
int failed(lua_State* L, EngResult r) {
    lua_pushnil(L);
    lua_pushstring(L, engGetLastErrorMessage());
    lua_pushinteger(L, (lua_Integer)r);
    return 3;
}

// An EngEntity: an integer handle, or a script's entity (self.entity).
EngEntity checkEntity(lua_State* L, int idx) {
    if (lua_isinteger(L, idx)) return (EngEntity)lua_tointeger(L, idx);
    auto* ref = static_cast<LuaBindings::EntityRef*>(luaL_testudata(L, idx, LuaBindings::kEntityMT));
    if (!ref) luaL_typeerror(L, idx, "an entity");
    if (ref->epoch != state(L)->host->epoch()) luaL_error(L, "stale entity reference from a previous play session");
    return (EngEntity)ref->id;
}
EngEntity optEntity(lua_State* L, int idx) { return lua_isnoneornil(L, idx) ? 0 : checkEntity(L, idx); }

float field(lua_State* L, int t, const char* k, int i) {
    if (lua_getfield(L, t, k) == LUA_TNIL) { lua_pop(L, 1); lua_rawgeti(L, t, i); }
    const float v = (float)luaL_optnumber(L, -1, 0.0);
    lua_pop(L, 1);
    return v;
}
// {x=, y=, z=} or {x, y, z}.
EngVec3 checkVec3(lua_State* L, int idx) {
    idx = lua_absindex(L, idx);
    luaL_checktype(L, idx, LUA_TTABLE);
    return EngVec3{field(L, idx, "x", 1), field(L, idx, "y", 2), field(L, idx, "z", 3)};
}
EngQuat checkQuat(lua_State* L, int idx) {
    idx = lua_absindex(L, idx);
    luaL_checktype(L, idx, LUA_TTABLE);
    return EngQuat{field(L, idx, "x", 1), field(L, idx, "y", 2), field(L, idx, "z", 3), field(L, idx, "w", 4)};
}
void pushVec3(lua_State* L, const EngVec3& v) {
    lua_createtable(L, 0, 3);
    lua_pushnumber(L, v.x); lua_setfield(L, -2, "x");
    lua_pushnumber(L, v.y); lua_setfield(L, -2, "y");
    lua_pushnumber(L, v.z); lua_setfield(L, -2, "z");
}
void pushQuat(lua_State* L, const EngQuat& q) {
    lua_createtable(L, 0, 4);
    lua_pushnumber(L, q.x); lua_setfield(L, -2, "x");
    lua_pushnumber(L, q.y); lua_setfield(L, -2, "y");
    lua_pushnumber(L, q.z); lua_setfield(L, -2, "z");
    lua_pushnumber(L, q.w); lua_setfield(L, -2, "w");
}

// A file a script names: inside the project, an ordinary file (script_paths.h).
// The reason is pushed and its std::string gone before luaL_argerror jumps.
bool refused(lua_State* L, ScriptHost::FileKind kind, std::string_view p) {
    const std::string why = state(L)->host->refuseFile(kind, p);
    if (why.empty()) return false;
    lua_pushlstring(L, why.data(), why.size());
    return true;
}
const char* checkPath(lua_State* L, int idx, ScriptHost::FileKind kind) {
    size_t n = 0;
    const char* p = luaL_checklstring(L, idx, &n);
    if (refused(L, kind, std::string_view(p, n))) luaL_argerror(L, idx, lua_tostring(L, -1));
    return p;
}

}  // namespace luaeng

namespace {

#include "capi/eng_lua.gen.inc"

using luaeng::State;

// ── Entities ─────────────────────────────────────────────────────────────────
ENG_LUA_MANUAL(engGetEntityName)
int l_getEntityName(lua_State* L) {
    const EngEntity ent = luaeng::checkEntity(L, 1);
    EngWorld* const w = luaeng::world(L);
    uint32_t len = 0;
    EngResult r = engGetEntityName(w, ent, nullptr, 0, &len);
    if (r != ENG_OK) return luaeng::failed(L, r);
    char* buf = static_cast<char*>(lua_newuserdatauv(L, (size_t)len + 1, 0));
    r = engGetEntityName(w, ent, buf, len + 1, &len);
    if (r != ENG_OK) return luaeng::failed(L, r);
    lua_pushlstring(L, buf, len);
    return 1;
}

// id[1] is zero in this version; both are returned, as the C API gives them.
ENG_LUA_MANUAL(engGetEntityStableId)
int l_getEntityStableId(lua_State* L) {
    const EngEntity ent = luaeng::checkEntity(L, 1);
    EngWorld* const w = luaeng::world(L);
    uint64_t id[2] = {0, 0};
    const EngResult r = engGetEntityStableId(w, ent, id);
    if (r != ENG_OK) return luaeng::failed(L, r);
    lua_pushinteger(L, (lua_Integer)id[0]);
    lua_pushinteger(L, (lua_Integer)id[1]);
    return 2;
}

ENG_LUA_MANUAL(engFindEntityByStableId)
int l_findEntityByStableId(lua_State* L) {
    const uint64_t id[2] = {(uint64_t)luaL_checkinteger(L, 1), (uint64_t)luaL_optinteger(L, 2, 0)};
    EngWorld* const w = luaeng::world(L);
    lua_pushinteger(L, (lua_Integer)engFindEntityByStableId(w, id));
    return 1;
}

// A script entity for a handle, and back: the two APIs meet here.
int l_entity(lua_State* L) {
    const EngEntity ent = luaeng::checkEntity(L, 1);
    State* s = luaeng::state(L);
    if (!s->host->world()) return luaL_error(L, "eng: the game is not running");
    LuaBindings::pushEntity(L, s->host->world()->entity((flecs::entity_t)ent), s->host);
    return 1;
}
int l_handle(lua_State* L) {
    lua_pushinteger(L, (lua_Integer)luaeng::checkEntity(L, 1));
    return 1;
}

// ── Components as tables ─────────────────────────────────────────────────────
// A component a script names (an integer handle or its name), read and written
// field by field: an engine one ("core.Transform") through its C API struct,
// a kit's or a script's through its registered fields, as entity:get does.
struct Shape {
    EngComponent id = 0;
    uint32_t size = 0;
    const CoreComponent* core = nullptr;
    const EntitySerde::DynamicLayout* layout = nullptr;
};

Shape checkShape(lua_State* L, int idx, EngWorld* w) {
    Shape sh;
    const char* name = nullptr;
    if (lua_type(L, idx) == LUA_TSTRING) {
        name = lua_tostring(L, idx);
        sh.id = engFindComponent(w, name);
        if (!sh.id) luaL_error(L, "eng: %s", engGetLastErrorMessage());
    } else {
        sh.id = (EngComponent)luaL_checkinteger(L, idx);
    }
    for (const CoreComponent& c : kCoreComponents)
        if (name ? std::strcmp(c.name, name) == 0 : engFindComponent(w, c.name) == sh.id) {
            sh.core = &c;
            sh.size = c.size;
            return sh;
        }
    const uint64_t flecsId = engInternalComponentId(w, sh.id);
    if (const auto* d = engInternalWorldFlecs(w)->try_get<EntitySerde::DynamicLayouts>())
        for (const auto& [n, layout] : d->byName)
            if (layout->id == flecsId) {
                sh.layout = layout.get();
                sh.size = layout->size;
                return sh;
            }
    luaL_error(L, "eng: component %d has no fields a script can read (an engine one this version gives only C)", (int)sh.id);
    return sh;
}
void pushShape(lua_State* L, const Shape& sh, const uint8_t* bytes) {
    if (sh.core) return sh.core->push(L, bytes);
    ScriptHost* h = luaeng::state(L)->host;
    lua_createtable(L, 0, (int)sh.layout->fields.size());
    for (const auto& f : sh.layout->fields) {
        LuaBindings::pushField(L, f, bytes + f.offset, h);
        lua_setfield(L, -2, f.name.c_str());
    }
}
void storeShape(lua_State* L, int idx, const Shape& sh, uint8_t* bytes) {
    if (sh.core) return sh.core->store(L, idx, bytes);
    LuaBindings::storeTable(L, idx, *sh.layout, bytes, luaeng::state(L)->host);
}

ENG_LUA_MANUAL(engGetComponent)
int l_getComponent(lua_State* L) {
    const EngEntity ent = luaeng::checkEntity(L, 1);
    EngWorld* const w = luaeng::world(L);
    const Shape sh = checkShape(L, 2, w);
    auto* bytes = static_cast<uint8_t*>(lua_newuserdatauv(L, sh.size, 0));
    const EngResult r = engGetComponent(w, ent, sh.id, bytes, sh.size);
    if (r != ENG_OK) return luaeng::failed(L, r);
    pushShape(L, sh, bytes);
    return 1;
}

// The fields the table names; the others keep their values.
ENG_LUA_MANUAL(engSetComponent)
int l_setComponent(lua_State* L) {
    const EngEntity ent = luaeng::checkEntity(L, 1);
    luaL_checktype(L, 3, LUA_TTABLE);
    EngWorld* const w = luaeng::world(L);
    const Shape sh = checkShape(L, 2, w);
    auto* bytes = static_cast<uint8_t*>(lua_newuserdatauv(L, sh.size, 0));
    EngResult r = engGetComponent(w, ent, sh.id, bytes, sh.size);
    if (r != ENG_OK) return luaeng::failed(L, r);
    storeShape(L, 3, sh, bytes);
    r = engSetComponent(w, ent, sh.id, bytes, sh.size);
    if (r != ENG_OK) return luaeng::failed(L, r);
    lua_pushboolean(L, 1);
    return 1;
}

// Its defaults, then the fields the table names, if one is given.
ENG_LUA_MANUAL(engAddComponent)
int l_addComponent(lua_State* L) {
    const EngEntity ent = luaeng::checkEntity(L, 1);
    const bool values = !lua_isnoneornil(L, 3);
    if (values) luaL_checktype(L, 3, LUA_TTABLE);
    EngWorld* const w = luaeng::world(L);
    const Shape sh = checkShape(L, 2, w);
    EngResult r;
    if (!values) {
        r = engAddComponent(w, ent, sh.id, nullptr, 0);
    } else {
        auto* bytes = static_cast<uint8_t*>(lua_newuserdatauv(L, sh.size, 0));
        std::memset(bytes, 0, sh.size);
        if (sh.layout && sh.layout->defaults.size() == sh.size) std::memcpy(bytes, sh.layout->defaults.data(), sh.size);
        storeShape(L, 3, sh, bytes);
        r = engAddComponent(w, ent, sh.id, bytes, sh.size);
    }
    if (r != ENG_OK) return luaeng::failed(L, r);
    lua_pushboolean(L, 1);
    return 1;
}

// eng.registerComponent{name=, revision=, flags=, fields={{name=, type=, count=}, ...}}:
// the fields laid out in order, each at its own alignment, as a C struct would be.
uint32_t fieldBytes(uint32_t type, uint32_t& align) {
    switch (type) {
        case ENG_FIELD_U8: case ENG_FIELD_I8: case ENG_FIELD_FIXED_STRING: align = 1; return 1;
        case ENG_FIELD_U16: case ENG_FIELD_I16: align = 2; return 2;
        case ENG_FIELD_BOOL32: case ENG_FIELD_I32: case ENG_FIELD_U32: case ENG_FIELD_F32: align = 4; return 4;
        case ENG_FIELD_VEC2: align = 4; return 8;
        case ENG_FIELD_VEC3: align = 4; return 12;
        case ENG_FIELD_QUAT: case ENG_FIELD_VEC4: align = 4; return 16;
        case ENG_FIELD_MAT4: align = 4; return 64;
        default: align = 8; return 8;   // I64, U64, F64, ENTITY, ASSET, BLOB
    }
}
ENG_LUA_MANUAL(engRegisterComponent)
int l_registerComponent(lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_getfield(L, 1, "name");
    const char* name = luaL_checkstring(L, -1);   // the table keeps it alive
    lua_pop(L, 1);
    lua_getfield(L, 1, "fields");
    luaL_checktype(L, -1, LUA_TTABLE);
    const int fields = lua_gettop(L);
    const lua_Integer n = (lua_Integer)lua_rawlen(L, fields);
    if (n < 1 || n > 256) return luaL_error(L, "eng.registerComponent: 1 to 256 fields");
    auto* fd = static_cast<EngFieldDesc*>(lua_newuserdatauv(L, sizeof(EngFieldDesc) * (size_t)n, 0));
    uint32_t offset = 0, maxAlign = 1;
    for (lua_Integer i = 1; i <= n; ++i) {
        lua_rawgeti(L, fields, i);
        luaL_checktype(L, -1, LUA_TTABLE);
        EngFieldDesc& f = fd[i - 1];
        f = EngFieldDesc{};
        lua_getfield(L, -1, "name");
        f.name = luaL_checkstring(L, -1);
        lua_pop(L, 1);
        lua_getfield(L, -1, "type");
        f.type = (EngFieldType)luaL_checkinteger(L, -1);
        lua_pop(L, 1);
        lua_getfield(L, -1, "count");
        f.count = (uint32_t)luaL_optinteger(L, -1, 0);
        lua_pop(L, 1);
        lua_pop(L, 1);
        uint32_t align = 1;
        const uint32_t one = fieldBytes(f.type, align);
        const uint32_t count = f.count > 1 ? f.count : 1;
        if (count > (1u << 20)) return luaL_error(L, "eng.registerComponent: field '%s' has too many values", f.name);
        offset = (offset + align - 1) / align * align;
        f.offset = offset;
        offset += one * count;
        if (align > maxAlign) maxAlign = align;
    }
    EngComponentDesc d = ENG_INIT(EngComponentDesc);
    d.name = name;
    d.fields = fd;
    d.field_count = (uint32_t)n;
    d.align = maxAlign;
    d.size = (offset + maxAlign - 1) / maxAlign * maxAlign;
    lua_getfield(L, 1, "revision");
    d.revision = (uint32_t)luaL_optinteger(L, -1, 0);
    lua_pop(L, 1);
    lua_getfield(L, 1, "flags");
    d.flags = (uint32_t)luaL_optinteger(L, -1, 0);
    lua_pop(L, 1);
    EngWorld* const w = luaeng::world(L);
    EngComponent out = 0;
    const EngResult r = engRegisterComponent(w, &d, &out);
    if (r != ENG_OK) return luaeng::failed(L, r);
    lua_pushinteger(L, (lua_Integer)out);
    return 1;
}

// ── Queries: the entities that match, a list at a time ───────────────────────
// eng.createQuery{{component, access}, ...}: access is eng.ACCESS_READ (the
// default), WRITE, WITH or WITHOUT. A script reads and writes the components of
// the entities eng.queryEntities gives through eng.getComponent and
// eng.setComponent; it never sees raw columns.
ENG_LUA_MANUAL(engCreateQuery)
int l_createQuery(lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    const lua_Integer n = (lua_Integer)lua_rawlen(L, 1);
    if (n < 1 || n > 16) return luaL_error(L, "eng.createQuery: 1 to 16 terms");
    EngWorld* const w = luaeng::world(L);
    auto* terms = static_cast<EngQueryTerm*>(lua_newuserdatauv(L, sizeof(EngQueryTerm) * (size_t)n, 0));
    for (lua_Integer i = 1; i <= n; ++i) {
        lua_rawgeti(L, 1, i);
        const int t = lua_gettop(L);
        luaL_checktype(L, t, LUA_TTABLE);
        lua_rawgeti(L, t, 1);
        const Shape sh = checkShape(L, lua_gettop(L), w);
        lua_rawgeti(L, t, 2);
        const EngAccess access = (EngAccess)luaL_optinteger(L, -1, ENG_ACCESS_READ);
        terms[i - 1] = EngQueryTerm{sh.id, access,
                                    access == ENG_ACCESS_WITH || access == ENG_ACCESS_WITHOUT ? 0u : sh.size, 0};
        lua_settop(L, t - 1);
    }
    EngQueryDesc d = ENG_INIT(EngQueryDesc);
    d.term_count = (uint32_t)n;
    d.terms = terms;
    State* s = luaeng::state(L);
    const void* was = engInternalSetOwner(w, s);   // dropped when the Play stops
    EngQuery q = 0;
    const EngResult r = engCreateQuery(w, &d, &q);
    engInternalSetOwner(w, was);
    if (r != ENG_OK) return luaeng::failed(L, r);
    lua_pushinteger(L, (lua_Integer)q);
    return 1;
}

int l_queryEntities(lua_State* L) {
    const EngQuery q = (EngQuery)luaL_checkinteger(L, 1);
    EngWorld* const w = luaeng::world(L);
    lua_newtable(L);
    const int list = lua_gettop(L);
    EngQueryIter* it = nullptr;
    EngResult r = engQueryBegin(w, q, &it);
    if (r != ENG_OK) return luaeng::failed(L, r);
    EngQueryBatch b = ENG_INIT(EngQueryBatch);
    lua_Integer at = 0;
    while (engQueryNext(it, &b))
        for (uint32_t i = 0; i < b.count; ++i) {
            lua_pushinteger(L, (lua_Integer)b.entities[i]);
            lua_rawseti(L, list, ++at);
        }
    r = engQueryEnd(it);
    if (r != ENG_OK) return luaeng::failed(L, r);
    return 1;
}

// ── Blobs: bytes, as Lua strings ─────────────────────────────────────────────
ENG_LUA_MANUAL(engCreateBlob)
int l_createBlob(lua_State* L) {
    size_t n = 0;
    const char* bytes = luaL_optlstring(L, 1, "", &n);
    if (n > UINT32_MAX) return luaL_error(L, "eng.createBlob: too many bytes");
    EngWorld* const w = luaeng::world(L);
    EngBlob b = 0;
    const EngResult r = engCreateBlob(w, n ? bytes : nullptr, (uint32_t)n, &b);
    if (r != ENG_OK) return luaeng::failed(L, r);
    lua_pushinteger(L, (lua_Integer)b);
    return 1;
}
ENG_LUA_MANUAL(engGetBlob)
int l_getBlob(lua_State* L) {
    const EngBlob b = (EngBlob)luaL_checkinteger(L, 1);
    EngWorld* const w = luaeng::world(L);
    const void* bytes = nullptr;
    uint32_t n = 0;
    const EngResult r = engGetBlob(w, b, &bytes, &n);
    if (r != ENG_OK) return luaeng::failed(L, r);
    lua_pushlstring(L, n ? static_cast<const char*>(bytes) : "", n);
    return 1;
}
ENG_LUA_MANUAL(engSetBlob)
int l_setBlob(lua_State* L) {
    const EngBlob b = (EngBlob)luaL_checkinteger(L, 1);
    size_t n = 0;
    const char* bytes = luaL_optlstring(L, 2, "", &n);
    if (n > UINT32_MAX) return luaL_error(L, "eng.setBlob: too many bytes");
    EngWorld* const w = luaeng::world(L);
    const EngResult r = engSetBlob(w, b, n ? bytes : nullptr, (uint32_t)n);
    if (r != ENG_OK) return luaeng::failed(L, r);
    lua_pushboolean(L, 1);
    return 1;
}

// ── The change stream ────────────────────────────────────────────────────────
ENG_LUA_MANUAL(engReadChanges)
int l_readChanges(lua_State* L) {
    const EngChangeStream s = (EngChangeStream)luaL_checkinteger(L, 1);
    EngWorld* const w = luaeng::world(L);
    lua_newtable(L);
    const int list = lua_gettop(L);
    auto* buf = static_cast<EngChange*>(lua_newuserdatauv(L, sizeof(EngChange) * 64, 0));
    lua_Integer at = 0;
    for (;;) {
        uint32_t count = 64;
        const EngResult r = engReadChanges(w, s, buf, &count);
        if (r != ENG_OK) return luaeng::failed(L, r);
        for (uint32_t i = 0; i < count; ++i) {
            lua_createtable(L, 0, 2);
            lua_pushinteger(L, (lua_Integer)buf[i].entity); lua_setfield(L, -2, "entity");
            lua_pushinteger(L, (lua_Integer)buf[i].kind);   lua_setfield(L, -2, "kind");
            lua_rawseti(L, list, ++at);
        }
        if (count < 64) break;
    }
    lua_settop(L, list);
    return 1;
}

// ── Physics ──────────────────────────────────────────────────────────────────
ENG_LUA_MANUAL(engRaycast)
int l_raycast(lua_State* L) {
    EngRay ray{};
    check_EngRay(L, 1, ray);
    EngWorld* const w = luaeng::world(L);
    EngRayHit hit{};
    const EngResult r = engRaycast(w, &ray, 1, &hit);
    if (r != ENG_OK) return luaeng::failed(L, r);
    push_EngRayHit(L, hit);
    return 1;
}

int pushContacts(lua_State* L, EngResult r, const EngContact* c, uint32_t n) {
    if (r != ENG_OK) return luaeng::failed(L, r);
    lua_createtable(L, (int)n, 0);
    for (uint32_t i = 0; i < n; ++i) {
        push_EngContact(L, c[i]);
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    return 1;
}
ENG_LUA_MANUAL(engGetContacts)
int l_getContacts(lua_State* L) {
    EngWorld* const w = luaeng::world(L);
    const EngContact* c = nullptr;
    uint32_t n = 0;
    const EngResult r = engGetContacts(w, &c, &n);
    return pushContacts(L, r, c, n);
}
ENG_LUA_MANUAL(engGetEntityContacts)
int l_getEntityContacts(lua_State* L) {
    const EngEntity ent = luaeng::checkEntity(L, 1);
    EngWorld* const w = luaeng::world(L);
    const EngContact* c = nullptr;
    uint32_t n = 0;
    const EngResult r = engGetEntityContacts(w, ent, &c, &n);
    return pushContacts(L, r, c, n);
}

// ── Navigation ───────────────────────────────────────────────────────────────
ENG_LUA_MANUAL(engNavFindPath)
int l_navFindPath(lua_State* L) {
    const EngVec3 from = luaeng::checkVec3(L, 1), to = luaeng::checkVec3(L, 2);
    EngWorld* const w = luaeng::world(L);
    uint32_t cap = 256, n = 0;
    auto* pts = static_cast<EngVec3*>(lua_newuserdatauv(L, sizeof(EngVec3) * cap, 0));
    EngResult r = engNavFindPath(w, from, to, pts, cap, &n);
    if (r == ENG_ERROR_BUFFER_TOO_SMALL && n > cap && n <= (1u << 20)) {
        cap = n;
        pts = static_cast<EngVec3*>(lua_newuserdatauv(L, sizeof(EngVec3) * cap, 0));
        r = engNavFindPath(w, from, to, pts, cap, &n);
    }
    if (r != ENG_OK) return luaeng::failed(L, r);
    lua_createtable(L, (int)n, 0);
    for (uint32_t i = 0; i < n; ++i) {
        luaeng::pushVec3(L, pts[i]);
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    return 1;
}

// ── Monitors ─────────────────────────────────────────────────────────────────
ENG_LUA_MANUAL(engGetMonitors)
int l_getMonitors(lua_State* L) {
    EngEngine* const e = luaeng::engine(L);
    uint32_t n = 0;
    EngResult r = engGetMonitors(e, nullptr, &n);
    if (r != ENG_OK && r != ENG_ERROR_BUFFER_TOO_SMALL) return luaeng::failed(L, r);
    auto* ms = static_cast<EngMonitor*>(lua_newuserdatauv(L, sizeof(EngMonitor) * (n ? n : 1), 0));
    r = engGetMonitors(e, ms, &n);
    if (r != ENG_OK) return luaeng::failed(L, r);
    lua_createtable(L, (int)n, 0);
    for (uint32_t i = 0; i < n; ++i) {
        lua_pushinteger(L, (lua_Integer)ms[i]);
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    return 1;
}
ENG_LUA_MANUAL(engGetMonitorModes)
int l_getMonitorModes(lua_State* L) {
    const EngMonitor m = (EngMonitor)luaL_checkinteger(L, 1);
    EngEngine* const e = luaeng::engine(L);
    uint32_t n = 0;
    EngResult r = engGetMonitorModes(e, m, nullptr, &n);
    if (r != ENG_OK && r != ENG_ERROR_BUFFER_TOO_SMALL) return luaeng::failed(L, r);
    auto* modes = static_cast<EngDisplayMode*>(lua_newuserdatauv(L, sizeof(EngDisplayMode) * (n ? n : 1), 0));
    r = engGetMonitorModes(e, m, modes, &n);
    if (r != ENG_OK) return luaeng::failed(L, r);
    lua_createtable(L, (int)n, 0);
    for (uint32_t i = 0; i < n; ++i) {
        push_EngDisplayMode(L, modes[i]);
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    return 1;
}

const luaL_Reg kManual[] = {
    {"getEntityName", l_getEntityName},
    {"getEntityStableId", l_getEntityStableId},
    {"findEntityByStableId", l_findEntityByStableId},
    {"entity", l_entity},
    {"handle", l_handle},
    {"getComponent", l_getComponent},
    {"setComponent", l_setComponent},
    {"addComponent", l_addComponent},
    {"registerComponent", l_registerComponent},
    {"createQuery", l_createQuery},
    {"queryEntities", l_queryEntities},
    {"createBlob", l_createBlob},
    {"getBlob", l_getBlob},
    {"setBlob", l_setBlob},
    {"readChanges", l_readChanges},
    {"raycast", l_raycast},
    {"getContacts", l_getContacts},
    {"getEntityContacts", l_getEntityContacts},
    {"navFindPath", l_navFindPath},
    {"getMonitors", l_getMonitors},
    {"getMonitorModes", l_getMonitorModes},
    {nullptr, nullptr},
};

void install(lua_State* L, void* p) {
    lua_createtable(L, 0, 128);
    lua_pushlightuserdata(L, p);
    luaL_setfuncs(L, kGenerated, 1);
    lua_pushlightuserdata(L, p);
    luaL_setfuncs(L, kManual, 1);
    for (const Constant& c : kConstants) {
        lua_pushinteger(L, c.value);
        lua_setfield(L, -2, c.name);
    }
    lua_setglobal(L, "eng");
}

void stop(void* p) { luaeng::release(static_cast<State*>(p)); }

}  // namespace

// Before plugins attach: the scripting provider installs `eng` when it makes
// its Lua state. The engine comes later (engInternalHostCModules).
void engInternalHostLua(EngineRuntime* rt) {
    if (!rt || !rt->ctx().scriptHost) return;
    auto s = std::make_shared<State>();
    s->rt = rt;
    s->host = rt->ctx().scriptHost;
    rt->ctx().scriptHost->setLuaLibrary(ScriptHost::LuaLibrary{&install, &stop, s});
}

void engInternalLuaEngine(EngineRuntime* rt, EngEngine* engine) {
    if (!rt || !rt->ctx().scriptHost) return;
    const ScriptHost::LuaLibrary& lib = rt->ctx().scriptHost->luaLibrary();
    if (lib.install != &install || !lib.state) return;   // not ours, or not given
    static_cast<State*>(lib.state.get())->engine = engine;
}
