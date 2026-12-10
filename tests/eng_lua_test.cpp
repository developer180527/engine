// eng_lua_test — the C API in game scripts, as `eng` (DR-0028).
//
// A script reaches the engine through the eng* functions every language uses,
// named the same (engCreateEntity is eng.createEntity). This plays scripts
// that call them and checks, from C++, what they did:
//   1. entities, names and parents; a failed call returns nil, the reason, the code
//   2. components as tables: the engine's (core.Transform) and one a script registers
//   3. queries, blobs, and the change stream
//   4. the sandbox: paths stay in the project, `eng` cannot be replaced, this
//      host gives scripts no engine, and what a Play took is let go at its stop
//   5. a refused path costs nothing that stays: the reason was a std::string
//      alive across Lua's longjmp, and every refusal leaked it (BUG-0232)
//   6. eng.registerComponent holds no string Lua may free: a name a metatable
//      gives is a fresh string nothing keeps, and the collector ran before the
//      engine read it (BUG-0238)
#include "assets/cooked_scene.h"
#include "capi/eng_internal.h"
#include "components/name.h"
#include "components/script_component.h"
#include "core/mem_counters.h"
#include "core/os/os_system.h"
#include "core/transform.h"
#include "plugins/lua_script_plugin.h"
#include "runtime/platform/headless_platform.h"
#include "runtime/runtime.h"

#include "animation/ozz_bridge.h"
#include "animation/skeleton_registry.h"
#include "components/mesh_renderer.h"
#include "components/skinned_mesh.h"
#include "render/skinned_vertex.h"
#include "scene/entity_serializer.h"

#include <assetlib/mesh_asset.h>
#include <assetlib/scene_asset.h>
#include <nlohmann/json.hpp>
#include <ozz/animation/offline/animation_builder.h>
#include <ozz/animation/offline/raw_animation.h>
#include <ozz/animation/runtime/animation.h>
#include <ozz/animation/runtime/skeleton.h>
#include <ozz/base/io/archive.h>
#include <ozz/base/io/stream.h>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <set>
#include <string>

namespace fs = std::filesystem;
static int g_failures = 0;
#define CHECK(c, ...) do { const bool ok_ = (c); std::printf(ok_ ? "  ok    " : "  FAIL  "); std::printf(__VA_ARGS__); \
                           std::printf("\n"); if (!ok_) ++g_failures; } while (0)

static void write(const fs::path& p, const std::string& s) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << s;
}

static std::set<std::string> names(EngineRuntime& e) {
    std::set<std::string> out;
    e.simWorld().each([&](const Name& n) { out.insert(n.value); });
    return out;
}

// A skinned cooked mesh, two bones and one clip, through the real writer (as
// mesh_ownership_test's): a template's character.
static std::vector<uint8_t> drainStream(ozz::io::MemoryStream& ms) {
    const int n = ms.Tell();
    std::vector<uint8_t> out((size_t)n);
    ms.Seek(0, ozz::io::Stream::kSet);
    ms.Read(out.data(), (size_t)n);
    return out;
}
static bool writeSkinnedMesh(const fs::path& out) {
    Skeleton s;
    s.bones.resize(2);
    s.bones[0].name = "root"; s.bones[0].parentIndex = -1;
    s.bones[1].name = "arm";  s.bones[1].parentIndex = 0;
    s.buildBoneMap();
    anim::buildOzzSkeleton(s);
    if (!s.ozz) return false;
    assetlib::MeshAsset m;
    m.header.version      = 6;
    m.header.vertexFlags  = assetlib::VF_POSITION | assetlib::VF_NORMAL | assetlib::VF_UV0
                          | assetlib::VF_TANGENT | assetlib::VF_JOINTS | assetlib::VF_WEIGHTS;
    m.header.vertexStride = sizeof(SkinnedVertex);
    m.header.vertexCount  = 3;
    m.header.indexStride  = 4;
    m.header.indexCount   = 3;
    m.header.boneCount    = 2;
    m.vertexData.assign((size_t)m.header.vertexCount * m.header.vertexStride, 0);
    const uint32_t idx[3] = { 0, 1, 2 };
    m.indexData.assign((const uint8_t*)idx, (const uint8_t*)idx + sizeof(idx));
    for (int i = 0; i < 3; ++i) { m.header.boundsMin[i] = -1.0f; m.header.boundsMax[i] = 1.0f; }
    for (const Bone& b : s.bones) {
        assetlib::CookedBone cb{};
        std::snprintf(cb.name, sizeof(cb.name), "%s", b.name.c_str());
        cb.parentIndex = b.parentIndex;
        cb.bindRotation[3] = 1.0f;
        cb.bindScale[0] = cb.bindScale[1] = cb.bindScale[2] = 1.0f;
        for (int k = 0; k < 16; ++k)
            cb.inverseBindMatrix[k] = cb.localBindMatrix[k] = (k % 5 == 0) ? 1.0f : 0.0f;
        m.bones.push_back(cb);
    }
    { ozz::io::MemoryStream ms; { ozz::io::OArchive a(&ms); a << *s.ozz; } m.skeletonBlob = drainStream(ms); }
    m.skeletonBlobDigest = assetlib::blobDigest(m.skeletonBlob);
    ozz::animation::offline::RawAnimation raw;
    raw.duration = 1.0f;
    raw.tracks.resize((size_t)s.ozz->num_joints());
    ozz::animation::offline::AnimationBuilder builder;
    auto built = builder(raw);
    if (!built) return false;
    assetlib::CookedClipBlob clip;
    clip.name = "idle"; clip.mappedTracks = clip.totalTracks = 2;
    { ozz::io::MemoryStream ms; { ozz::io::OArchive a(&ms); a << *built; } clip.blob = drainStream(ms); }
    clip.blobDigest = assetlib::blobDigest(clip.blob);
    m.clips.push_back(std::move(clip));
    return assetlib::saveMesh(m, out);
}

// What every check script starts with: ok(label, cond) names an entity
// "ok:label" or "FAIL:label", and C++ reads the names.
static const char* kPrelude =
    "local function ok(label, cond) eng.createEntity((cond and 'ok:' or 'FAIL:') .. label) end\n";

static void check(const std::set<std::string>& made, const char* label) {
    const std::string l(label);
    CHECK(made.count("ok:" + l) && !made.count("FAIL:" + l), "%s", label);
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("eng_lua_test\n");
    const fs::path root = fs::temp_directory_path() /
        ("eng_lua_" + std::to_string(engine::os::processId()) + "_" +
         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root);
    // 60 s a callback, not 2: part 6 makes 400000 tables a lookup to bring the
    // collector round, and under TSan that alone ran past 2 s, so the script
    // was stopped before it registered anything (BUG-0245).
    write(root / "project.json", "{\"name\":\"t\",\"scripting\":{\"timeLimitSeconds\":60}}");

    // Structural changes a script makes wait for the end of its callback, as
    // a C kit system's do: onStart makes, onUpdate (the next scope) reads.
    write(root / "assets/scripts/api.lua", std::string(kPrelude) +
        "local M = {}\n"
        "local a, b, d, hp, blob, tp, tm\n"
        "function M:onStart()\n"
        "  ok('eng is there', type(eng) == 'table' and eng.getApiVersion() > 0)\n"
        "  a = eng.createEntity('Alpha')\n"
        "  ok('createEntity gives a handle', math.type(a) == 'integer' and a ~= 0)\n"
        "  b = eng.createEntity()\n"
        "  ok('setEntityParent', eng.setEntityParent(b, a) == true)\n"
        "  ok('self.entity is an entity', math.type(self.entity) == 'integer' and self.entity == eng.findEntity('Host'))\n"
        "  tp = eng.createEntity('Tele'); eng.addComponent(tp, 'core.Transform', {})\n"
        "  local r, why, code = eng.destroyEntity(987654321)\n"
        "  ok('a failed call is nil, why, code', r == nil and type(why) == 'string' and #why > 0\n"
        "     and math.type(code) == 'integer' and code ~= eng.OK)\n"
        "  d = eng.createEntity('Doomed')\n"
        "  ok('destroyEntity', eng.destroyEntity(d) == true)\n"
        "  local t = eng.getComponent(self.entity, 'core.Transform')\n"
        "  ok('a transform is a table', t and t.position and t.scale.x == 1)\n"
        "  ok('setComponent', eng.setComponent(self.entity, 'core.Transform', {position = {x = 4, y = 5, z = 6}}))\n"
        "  ok('fields not given keep theirs', eng.getComponent(self.entity, 'core.Transform').scale.y == 1)\n"
        "  ok('addComponent core.Camera', eng.addComponent(a, 'core.Camera', {clear_color = {0.25, 0.5}}))\n"
        "  hp = eng.registerComponent{name = 'test.Health', fields = {\n"
        "      {name = 'hp', type = eng.FIELD_I32}, {name = 'regen', type = eng.FIELD_F32},\n"
        "      {name = 'at', type = eng.FIELD_VEC3}}}\n"
        "  ok('registerComponent', math.type(hp) == 'integer' and hp ~= 0)\n"
        "  ok('addComponent with values', eng.addComponent(a, 'test.Health', {hp = 75, regen = 0.5}))\n"
        "  ok('an unknown component raises', not pcall(eng.getComponent, a, 'no.Such'))\n"
        "  blob = eng.createBlob('a\\0b')\n"
        "  ok('blobs are bytes', eng.getBlob(blob) == 'a\\0b' and eng.setBlob(blob, 'xyz') and eng.getBlob(blob) == 'xyz')\n"
        "  ok('a path out of the project raises', not pcall(eng.playSound, '../outside.wav'))\n"
        "  ok('eng cannot be replaced', not pcall(function() eng.createEntity = nil end)\n"
        "     and type(eng.createEntity) == 'function')\n"
        "  local okw, err = pcall(eng.getPrimaryWindow)\n"
        "  ok('no engine here: window calls raise', not okw and tostring(err):find('no engine') ~= nil)\n"
        "  ok('no lifecycle: no engDestroyWorld', eng.destroyWorld == nil and eng.createEngine == nil)\n"
        "  tm = eng.createTimer(0, false)\n"
        "  ok('createTimer', math.type(tm) == 'integer' and tm ~= 0 and eng.createTimer(-1, false) == nil)\n"
        "end\n"
        "function M:onUpdate(dt)\n"
        "  if self.done then return end\n"
        "  self.done = true\n"
        "  ok('getEntityName', eng.getEntityName(a) == 'Alpha')\n"
        "  ok('findEntity', eng.findEntity('Alpha') == a)\n"
        "  ok('getEntityParent', eng.getEntityParent(b) == a)\n"
        "  ok('destroyed is not alive', not eng.isEntityAlive(d))\n"
        "  ok('takeTimerFires', eng.getTimerRemaining(tm) == 0 and eng.takeTimerFires(tm) == 1\n"
        "     and eng.takeTimerFires(tm) == nil and eng.destroyTimer(tm) == nil)\n"
        "  local c = eng.getComponent(a, 'core.Camera')\n"
        "  ok('a camera, with its colour a list', c and c.clear_color[1] == 0.25 and c.clear_color[2] == 0.5)\n"
        "  local h = eng.getComponent(a, hp)\n"
        "  ok('getComponent by handle', h and h.hp == 75 and h.regen == 0.5)\n"
        "  ok('hasComponent', eng.hasComponent(a, hp) and not eng.hasComponent(b, hp))\n"
        "  local q = eng.createQuery{{'test.Health'}, {'core.Camera', eng.ACCESS_WITH}}\n"
        "  local list = eng.queryEntities(q)\n"
        "  ok('a query lists what matches', #list == 1 and list[1] == a)\n"
        "  eng.createEntity('q:' .. q)\n"
        "  local t = eng.getTime()\n"
        "  ok('getTime', t and t.delta_seconds > 0 and t.elapsed_seconds > 0 and t.frame >= 1)\n"
        "  local m, why, code = eng.loadMesh('no/such.cmesh')\n"
        "  ok('a mesh not there is nil, why, NOT_FOUND', m == nil and type(why) == 'string' and code == eng.ERROR_NOT_FOUND)\n"
        "  ok('a mesh out of the project raises', not pcall(eng.loadMesh, '../out.cmesh'))\n"
        "  ok('nothing loading', eng.isAssetLoading('no/such.cmesh') == false and eng.getLoadedMesh('no/such.cmesh') == 0)\n"
        "  local n = eng.getAssetCounts()\n"
        "  ok('getAssetCounts', n and math.type(n.meshes) == 'integer')\n"
        "  ok('the scene Play started with', eng.getLoadedSceneCount() == 1 and eng.loadScene('no/such.scene') == nil\n"
        "     and eng.getSceneEntityCount(42) == nil and eng.isSceneReady('no/such.scene') == false\n"
        "     and eng.changeScene('no/such.cooked') == nil and eng.getLoadedSceneCount() == 1)\n"
        "  ok('a scene out of the project raises', not pcall(eng.changeScene, '../out.cooked'))\n"
        "  ok('teleport', eng.teleport(tp, {x = 7, y = 8, z = 9}) == true)\n"
        "  ok('a velocity that is not finite raises', not pcall(eng.setVelocity, tp, {x = 0/0, y = 0, z = 0}))\n"
        "  ok('an impulse on a dead entity is refused', eng.applyImpulse(d, {x = 1, y = 0, z = 0}) == nil)\n"
        "  local r1 = eng.teleport(tp, {x = 2e9, y = 0, z = 0})\n"
        "  ok('a misspelt core field raises', not pcall(eng.setComponent, tp, 'core.Transform', {positon = {x = 1}}))\n"
        "  local lt = eng.createEntity('Lamp')\n"
        "  ok('a value a core field cannot hold raises', not pcall(eng.addComponent, lt, 'core.Light', {cast_shadows = 256})\n"
        "     and not eng.hasComponent(lt, eng.findComponent('core.Light')))\n"
        // tp was made during the simulation, so it has a stable id and its
        // teleports are commands, applied at the step: the one to 7 has not
        // happened yet. The refused one must never happen.
        "  ok('a position beyond 1e9 is refused, not done in silence', r1 == nil\n"
        "     and eng.getComponent(tp, 'core.Transform').position.x < 1e9)\n"
        "  ok('a velocity beyond 1e9 is refused', eng.setVelocity(tp, {x = 0, y = 3e38, z = 0}) == nil)\n"
        "  ok('an impulse beyond 1e9 is refused', eng.applyImpulse(tp, {x = -5e9, y = 0, z = 0}) == nil)\n"
        "end\n"
        "return M\n");

    // The second Play: what the first took was let go.
    write(root / "assets/scripts/again.lua", std::string(kPrelude) +
        "local M = {}\n"
        "function M:onStart()\n"
        "  ok('a second Play takes the new world', eng.findEntity('Alpha') == 0 and eng.createEntity('Beta') ~= 0)\n"
        "  ok('the first Play\\'s query was dropped', eng.destroyQuery(" "PREV_Q" ") == nil)\n"
        "end\n"
        "return M\n");

    // 5. a refused path, many times, through eng.playSound and eng.loadMesh.
    write(root / "assets/scripts/refuse.lua",
        "local M = {}\n"
        "function M:onUpdate(dt)\n"
        "  self.n = (self.n or 0) + 1\n"
        "  if self.n < 3 then return end\n"
        "  for i = 1, 2000 do pcall(eng.loadMesh, '../outside/of/the/project/mesh.cmesh')\n"
        "                     pcall(eng.playSound, '../outside/of/the/project/sound.wav') end\n"
        "end\n"
        "return M\n");

    // 6. Every name comes from an __index metamethod: a long string, made
    // fresh, held by nothing once the binding pops it. The field's `type`
    // lookup makes enough garbage for the collector to run (scripts have no
    // collectgarbage) and fills the freed memory with strings of the
    // same size, so a binding holding the old pointer registers those instead.
    write(root / "assets/scripts/names.lua", std::string(kPrelude) +
        "local M = {}\n"
        "local keep = {}\n"
        "local function fill() for i = 1, 400000 do local _ = {i, i} end\n"
        "  for i = 1, 64 do keep[#keep + 1] = 'test.' .. string.rep('h', 100) end\n"
        "  for i = 1, 64 do keep[#keep + 1] = 'f' .. string.rep('g', 100) end end\n"
        "local field = {__index = function(t, k)\n"
        "  if k == 'name' then return 'f' .. string.rep('v', 100) end\n"
        "  if k == 'type' then fill(); return eng.FIELD_I32 end end}\n"
        "function M:onStart()\n"
        "  local desc = setmetatable({fields = {setmetatable({}, field)}},\n"
        "    {__index = function(t, k) if k == 'name' then return 'test.' .. string.rep('n', 100) end end})\n"
        "  local c, why = eng.registerComponent(desc)\n"
        "  if not c then eng.createEntity('why:' .. tostring(why)) end\n"
        "  ok('registered', math.type(c) == 'integer' and c ~= 0)\n"
        "  ok('under the name it was given', eng.findComponent('test.' .. string.rep('n', 100)) == c)\n"
        "  ok('not under what took its memory', eng.findComponent('test.' .. string.rep('h', 100)) == 0)\n"
        "  local e = eng.createEntity('NamesHost')\n"
        "  ok('its field has the name it was given', eng.addComponent(e, c, {['f' .. string.rep('v', 100)] = 3}) == true)\n"
        "end\n"
        "return M\n");

    EngineConfig cfg;
    cfg.openAssetDatabase = false; cfg.autoDetectProject = false; cfg.defaultScene = false;
    cfg.projectRoot = root;
    EngineRuntime e;
    if (!e.init(cfg, std::make_unique<HeadlessPlatform>())) { std::printf("  FAIL  init\n"); return 1; }
    e.plugins().add(std::make_shared<LuaScriptPlugin>());
    engInternalHostLua(&e);
    e.attachPlugins();

    std::printf("-- 1..4. what a script does through eng\n");
    e.ctx().ecs.entity().set<Name>({"Host"}).set<Transform>({}).set<ScriptComponent>({"assets/scripts/api.lua"});
    e.startSimulation(EngineRuntime::SimMode::Snapshot);
    e.tick(1.0f / 60.0f);
    e.tick(1.0f / 60.0f);
    std::set<std::string> made = names(e);
    for (const char* l : {"eng is there", "createEntity gives a handle", "getEntityName", "findEntity",
                          "setEntityParent", "getEntityParent", "self.entity is an entity",
                          "a failed call is nil, why, code", "destroyEntity",
                          "destroyed is not alive", "a transform is a table", "setComponent",
                          "fields not given keep theirs", "addComponent core.Camera", "a camera, with its colour a list",
                          "registerComponent", "addComponent with values", "getComponent by handle", "hasComponent",
                          "an unknown component raises", "a query lists what matches", "blobs are bytes",
                          "a path out of the project raises", "eng cannot be replaced",
                          "no engine here: window calls raise", "no lifecycle: no engDestroyWorld", "getTime",
                          "createTimer", "takeTimerFires",
                          "a mesh not there is nil, why, NOT_FOUND", "a mesh out of the project raises",
                          "nothing loading", "getAssetCounts", "the scene Play started with", "a scene out of the project raises", "teleport",
                          "a velocity that is not finite raises", "an impulse on a dead entity is refused",
                          "a position beyond 1e9 is refused, not done in silence", "a velocity beyond 1e9 is refused",
                          "an impulse beyond 1e9 is refused", "a misspelt core field raises",
                          "a value a core field cannot hold raises"})
        check(made, l);
    bool moved = false;
    e.simWorld().each([&](const Name& n, const Transform& t) {
        if (n.value == "Host") moved = t.position.x == 4.0f && t.position.y == 5.0f && t.position.z == 6.0f;
    });
    CHECK(moved, "the transform a script set is the engine's");
    bool teleported = false;
    e.simWorld().each([&](const Name& n, const Transform& t) {
        if (n.value == "Tele") teleported = t.position.x == 7.0f && t.position.y == 8.0f && t.position.z == 9.0f;
    });
    CHECK(teleported, "eng.teleport moved the entity");
    for (const auto& n : made)
        if (n.rfind("FAIL:", 0) == 0) std::printf("        (%s)\n", n.c_str());
    // The query handle, for the second Play to try.
    long long q = 0;
    for (const auto& n : made)
        if (n.rfind("q:", 0) == 0) q = std::stoll(n.substr(2));
    CHECK(q != 0, "the first Play made a query (%lld)", q);
    e.stopSimulation();

    std::printf("-- 4. a second Play\n");
    {
        std::ifstream in(root / "assets/scripts/again.lua");
        std::string s((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        s.replace(s.find("PREV_Q"), 6, std::to_string(q));
        write(root / "assets/scripts/again.lua", s);
    }
    e.ctx().ecs.each([](flecs::entity en, ScriptComponent& sc) { sc.scriptPath = "assets/scripts/again.lua"; (void)en; });
    e.startSimulation(EngineRuntime::SimMode::Snapshot);
    e.tick(1.0f / 60.0f);
    made = names(e);
    check(made, "a second Play takes the new world");
    check(made, "the first Play's query was dropped");
    e.stopSimulation();

    std::printf("-- 6. registerComponent's names outlive Lua's collector (BUG-0238)\n");
    e.ctx().ecs.each([](flecs::entity en, ScriptComponent& sc) { sc.scriptPath = "assets/scripts/names.lua"; (void)en; });
    e.startSimulation(EngineRuntime::SimMode::Snapshot);
    e.tick(1.0f / 60.0f);
    made = names(e);
    for (const char* l : {"registered", "under the name it was given", "not under what took its memory",
                          "its field has the name it was given"})
        check(made, l);
    for (const auto& n : made)
        if (n.rfind("why:", 0) == 0) std::printf("        (%s)\n", n.c_str());
    e.stopSimulation();

    std::printf("-- 5. a refused path leaves nothing behind (BUG-0232)\n");
    e.ctx().ecs.each([](flecs::entity en, ScriptComponent& sc) { sc.scriptPath = "assets/scripts/refuse.lua"; (void)en; });
    e.startSimulation(EngineRuntime::SimMode::Snapshot);
#if ENGINE_MEM_COUNT
    {
        e.tick(1.0f / 60.0f);   // warm: the script loaded, its instance made
        e.tick(1.0f / 60.0f);
        auto live = [] { auto& c = prof::memCounters(); return (long long)c.allocCount.load() - (long long)c.freeCount.load(); };
        const long long before = live();
        e.tick(1.0f / 60.0f);   // its third update: the refusals
        const long long grew = live() - before;
        CHECK(grew < 400, "4000 refusals leave %lld allocations live (a leak leaves one each)", grew);
    }
#else
    std::printf("  skip  (no allocation counters in this build)\n");
#endif
    e.stopSimulation();

    std::printf("-- 7. templates (WO-110)\n");
    {
        // A cooked template: a root with a child and a component that names the
        // child. Each copy is its own: its ids, its child, its reference. Ids
        // as the editor makes them: 64-bit (a number under 2^32 in a component
        // is a number, not an id, and is not remapped: prefab.h). And what a
        // load sets and reads back, which a script's deferred scope once made
        // abort: a component of a kit not loaded, a skinned mesh, a mesh whose
        // cooked file is gone.
        const uint64_t root11 = 0x5eed000000000011ull, lid12 = 0x5eed000000000012ull,
                       body13 = 0x5eed000000000013ull, ghost14 = 0x5eed000000000014ull;
        CHECK(writeSkinnedMesh(root / ".cache/meshs/skin.cooked"), "a skinned cooked mesh written");
        const nlohmann::json crate = {{"prefab", 1}, {"entities", {
            {{"id", root11}, {"name", "Crate"}, {"transform", nlohmann::json::object()}, {"test.Link", {{"target", lid12}}}},
            {{"id", lid12}, {"parentId", root11}, {"name", "Lid"}, {"transform", nlohmann::json::object()},
             {"other.Unloaded", {{"x", 1}}}},
            {{"id", body13}, {"parentId", root11}, {"name", "Body"}, {"transform", nlohmann::json::object()},
             {"meshRenderer", {{"cookedPath", "meshs/skin.cooked"}}}},
            {{"id", ghost14}, {"parentId", root11}, {"name", "Ghost"}, {"transform", nlohmann::json::object()},
             {"meshRenderer", {{"cookedPath", "meshs/gone.cooked"}}}}}}};
        assetlib::SceneAsset cooked;
        cooked_scene::encode(crate, cooked);
        fs::create_directories(root / ".cache/prefabs");
        CHECK(assetlib::saveScene(cooked, root / ".cache/prefabs/Crate.cooked"), "a cooked template written");
        // A template with a script: a copy's script starts, runs and ends.
        const nlohmann::json guard = {{"prefab", 1}, {"entities", {
            {{"id", 0x5eed000000000021ull}, {"name", "Guard"}, {"transform", nlohmann::json::object()},
             {"script", {{"path", "assets/scripts/guard.lua"}}}}}}};
        assetlib::SceneAsset guardCooked;
        cooked_scene::encode(guard, guardCooked);
        CHECK(assetlib::saveScene(guardCooked, root / ".cache/prefabs/Guard.cooked"), "a scripted template written");
        assetlib::SceneAsset plain;
        cooked_scene::encode({{"entities", nlohmann::json::array()}}, plain);
        fs::create_directories(root / ".cache/scenes");
        assetlib::saveScene(plain, root / ".cache/scenes/Plain.cooked");
    }
    write(root / "assets/scripts/guard.lua",
        "local M = {}\n"
        "function M:onStart() eng.createEntity('guard:started') end\n"
        "function M:onUpdate(dt) if not self.ran then self.ran = true; eng.createEntity('guard:updated') end end\n"
        "function M:onDestroy() eng.createEntity('guard:destroyed') end\n"
        "return M\n");
    write(root / "assets/scripts/spawn.lua", std::string(kPrelude) +
        "local M = {}\n"
        "local a, b, n, g = 0, 0, 0, 0\n"
        "function M:onStart()\n"
        "  eng.registerComponent{name = 'test.Link', fields = {{name = 'target', type = eng.FIELD_ENTITY}}}\n"
        "end\n"
        "function M:onUpdate(dt)\n"
        "  n = n + 1\n"
        "  if n == 1 then\n"
        "    a = eng.spawnPrefab('prefabs/Crate.cooked'); b = eng.spawnPrefab('prefabs/Crate.cooked')\n"
        "    g = eng.spawnPrefab('prefabs/Guard.cooked')\n"
        "    ok('spawnPrefab gives a root', math.type(a) == 'integer' and a ~= 0 and math.type(b) == 'integer' and a ~= b)\n"
        "    local r, why, code = eng.spawnPrefab('scenes/Plain.cooked')\n"
        "    ok('a scene is not a template', r == nil and code == eng.ERROR_NOT_FOUND and why:find('not a cooked template') ~= nil)\n"
        "    ok('a template not there', eng.spawnPrefab('prefabs/None.cooked') == nil)\n"
        "    ok('a template out of the project raises', not pcall(eng.spawnPrefab, '../x.cooked'))\n"
        "  elseif n == 2 then\n"
        "    local la, lb = eng.getComponent(a, 'test.Link'), eng.getComponent(b, 'test.Link')\n"
        "    ok('a copy is the template', eng.getEntityName(a) == 'Crate' and la and eng.getEntityName(la.target) == 'Lid')\n"
        "    ok('its child is its own', eng.getEntityParent(la.target) == a and eng.getEntityParent(lb.target) == b\n"
        "       and la.target ~= lb.target)\n"
        "    ok('each copy has its own ids', eng.getEntityStableId(a) ~= eng.getEntityStableId(b)\n"
        "       and eng.getEntityStableId(la.target) ~= eng.getEntityStableId(lb.target))\n"
        "    ok('a template is not a scene', eng.getLoadedSceneCount() == 1)\n"
        "    ok('destroying the root takes the copy', eng.destroyEntity(a) == true)\n"
        "  elseif n == 3 then\n"
        "    local lb = eng.getComponent(b, 'test.Link')\n"
        "    ok('the other copy stays', eng.isEntityAlive(b) and eng.isEntityAlive(lb.target))\n"
        "    eng.destroyEntity(g)\n"
        "  end\n"
        "end\n"
        "return M\n");
    e.ctx().ecs.each([](flecs::entity en, ScriptComponent& sc) { sc.scriptPath = "assets/scripts/spawn.lua"; (void)en; });
    e.startSimulation(EngineRuntime::SimMode::Snapshot);
    for (int i = 0; i < 6; ++i) e.tick(1.0f / 60.0f);
    {
        const std::set<std::string> made = names(e);
        int started = 0;
        e.simWorld().each([&](const Name& nm) { started += nm.value == "guard:started"; });
        CHECK(started == 1, "a spawned copy's script starts once (%d)", started);
        CHECK(made.count("guard:updated"), "a spawned copy's script updates");
        CHECK(made.count("guard:destroyed"), "a destroyed copy's script gets onDestroy");
        for (const char* l : {"spawnPrefab gives a root", "a scene is not a template", "a template not there",
                              "a template out of the project raises", "a copy is the template", "its child is its own",
                              "each copy has its own ids", "a template is not a scene",
                              "destroying the root takes the copy", "the other copy stays"})
            check(made, l);
        int lids = 0;
        e.simWorld().each([&](const Name& nm) { lids += nm.value == "Lid"; });
        CHECK(lids == 1, "the destroyed copy's child went with it (%d left)", lids);
        // What the load set and read back, in the copy that stayed.
        bool kept = false, skinned = false, pendingLeft = false, unresolved = false;
        e.simWorld().each([&](flecs::entity en, const Name& nm) {
            if (nm.value == "Lid")
                if (const auto* u = en.try_get<UnknownComponents>()) kept = u->blobs.count("other.Unloaded") != 0;
            if (nm.value == "Body") {
                const SkinnedMesh* sm = en.try_get<SkinnedMesh>();
                skinned = sm && sm->skeleton.valid() && en.has<MeshRenderer>();
                pendingLeft = en.has<EntitySerde::PendingSkin>();
            }
            if (nm.value == "Ghost") unresolved = en.has<UnresolvedMesh>();
        });
        CHECK(kept, "a component of a kit not loaded is kept in a spawned copy");
        CHECK(skinned && !pendingLeft, "a spawned copy's skinned mesh is wired (skinned %d, pending left %d)",
              skinned, pendingLeft);
        CHECK(unresolved, "a spawned copy's missing mesh is kept unresolved");
        // Each part names its own copy's root, by the copy's fresh id.
        int parts = 0, rooted = 0;
        e.simWorld().each([&](flecs::entity en, const PrefabPart& pp) {
            if (pp.root == en.get<EntityId>().value) return;   // a root
            ++parts;
            const flecs::entity up = en.parent();
            rooted += up.is_alive() && up.has<EntityId>() && up.get<EntityId>().value == pp.root;
        });
        CHECK(parts > 0 && rooted == parts, "a copy's parts name their own root's id (%d of %d)", rooted, parts);
    }
    e.stopSimulation();
    e.shutdown();

    std::error_code ec;
    fs::remove_all(root, ec);
    if (g_failures) { std::printf("eng_lua_test: %d failure(s)\n", g_failures); return 1; }
    std::printf("eng_lua_test: ok\n");
    return 0;
}
