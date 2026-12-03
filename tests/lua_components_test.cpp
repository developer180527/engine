// lua_components_test: a Lua script reads and changes what a kit registered
// through the C API (WO-110): get, set, add, has, remove. Every kind of field
// goes there and back, and a wrong name, value or entity is a Lua error that
// changes nothing. The script counts what went wrong into a component.
#include <eng/engine.h>

#include "capi/eng_internal.h"
#include "components/name.h"
#include "components/script_component.h"
#include "core/transform.h"
#include "plugins/lua_script_plugin.h"
#include "runtime/platform/headless_platform.h"
#include "runtime/runtime.h"

#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>

namespace fs = std::filesystem;
static int g_failures = 0;
#define CHECK(c, ...) do { const bool good_ = (c); std::printf(good_ ? "  ok    " : "  FAIL  "); std::printf(__VA_ARGS__); \
                           std::printf("\n"); if (!good_) ++g_failures; } while (0)

struct All {
    uint32_t flag; int32_t i32; uint64_t u64; double f64; uint64_t other;
    float v3[3]; float hp; uint8_t u8; int8_t i8; int16_t i16; char text[12]; float list[4]; float quat[4];
};
struct Health { float hp, max; };

static const char* kScript = R"lua(
local M = {}
local fails, checks = {}, 0
local function ok(c, what) checks = checks + 1; if not c then fails[#fails+1] = what end end
local function refused(what, f, ...) local good, err = pcall(f, ...); ok(not good, what .. " was accepted"); return err end
local step = 0
local startOk = false
function M:onStart()
  startOk = pcall(function() self.entity:has("late.Thing") end)
end
function M:onUpdate(dt)
  step = step + 1
  local e = self.entity
  if step == 1 then
    ok(startOk, "onStart sees what a kit registers at its start")
    local h = e:get("game.Health")
    ok(h and h.hp == 100 and h.max == 100, "the defaults")
    e:set("game.Health", {hp = 40})
    h = e:get("game.Health")
    ok(h.hp == 40 and h.max == 100, "a partial set, seen at once")
    ok(e:has("game.Health") and not e:has("game.Other"), "has")
    ok(e:get("game.Other") == nil, "get of one it has not")

    local other = World.find("Friend")
    e:set("game.All", {flag = true, i32 = -5, u64 = 1 << 62, f64 = 0.1, other = other, v3 = {x=1, y=2, z=3},
                       hp = 1.5, u8 = 255, i8 = -128, i16 = 300, text = "hello", list = {1, 2, 3, 4}, quat = {w = 1}})
    local a = e:get("game.All")
    ok(a.flag == true and a.i32 == -5 and a.u64 == 1 << 62 and a.f64 == 0.1, "numbers")
    ok(a.other and a.other:name() == "Friend", "an entity")
    ok(a.v3.x == 1 and a.v3.y == 2 and a.v3.z == 3 and a.hp == 1.5, "a vec3")
    ok(a.u8 == 255 and a.i8 == -128 and a.i16 == 300, "small numbers")
    ok(a.text == "hello" and a.list[4] == 4 and a.quat.w == 1, "text, a list, a quat")
    e:set("game.All", {v3 = {y = 9}, list = {[1] = 7}, other = false, text = ""})
    a = e:get("game.All")
    ok(a.v3.x == 1 and a.v3.y == 9 and a.list[1] == 7 and a.list[2] == 2, "parts of a vec3 and a list")
    ok(a.other == nil and a.text == "", "no entity, no text")

    ok(refused("an unknown component", e.get, e, "game.Nope"):find("game.Nope"), "it is named")
    ok(refused("an unknown field", e.set, e, "game.Health", {hpp = 1}):find("hpp"), "it is named")
    refused("text for a number", e.set, e, "game.Health", {hp = "many"})
    refused("a number as text", e.set, e, "game.Health", {hp = "5"})
    refused("NaN", e.set, e, "game.Health", {hp = 0/0})
    refused("infinity", e.set, e, "game.Health", {hp = math.huge})
    refused("too big a byte", e.set, e, "game.All", {u8 = 256})
    refused("a negative byte", e.set, e, "game.All", {u8 = -1})
    refused("half a whole number", e.set, e, "game.All", {i32 = 1.5})
    refused("a number for a flag", e.set, e, "game.All", {flag = 1})
    refused("text too long", e.set, e, "game.All", {text = "123456789012"})
    refused("a zero byte in text", e.set, e, "game.All", {text = "a\0b"})
    refused("a list too long", e.set, e, "game.All", {list = {1,2,3,4,5}})
    refused("a vec3 that is a number", e.set, e, "game.All", {v3 = 3})
    refused("an entity that is a number", e.set, e, "game.All", {other = 12})
    refused("no table", e.set, e, "game.Health", nil)
    refused("a numbered field", e.set, e, "game.Health", {5})
    refused("a good field with a bad one", e.set, e, "game.Health", {hp = 1, max = "x"})
    refused("set of one it has not", e.set, e, "game.Other", {hp = 1})
    refused("add of one it has", e.add, e, "game.Health")
    refused("a Lua table as the entity", e.get, {}, "game.Health")
    h = e:get("game.Health")
    ok(h.hp == 40 and h.max == 100, "a refused set changes nothing")
    -- a table that runs code when read: it is read raw
    e:set("game.Health", setmetatable({hp = 41}, {__index = function() error("ran") end, __pairs = function() error("ran") end}))
    ok(e:get("game.Health").hp == 41, "a metatable is not run")

    e:add("game.Other", {hp = 7})
    other:destroy()
    local made = World.create("Made"); made:add("game.Health", {max = 3})
  elseif step == 2 then
    ok(e:has("game.Other") and e:get("game.Other").hp == 7, "add, next step")
    e:remove("game.Other")
    local made = World.find("Made")
    ok(made and made:get("game.Health").hp == 100 and made:get("game.Health").max == 3, "added to a new entity")
    self.gone = made; made:destroy()
  elseif step == 3 then
    ok(not e:has("game.Other"), "remove")
    refused("a destroyed entity", self.gone.get, self.gone, "game.Health")
    refused("set on a destroyed entity", self.gone.set, self.gone, "game.Health", {hp = 1})
    for _, f in ipairs(fails) do Log.error("TEST " .. f) end
    e:set("game.Health", {hp = #fails, max = checks})
  end
end
return M
)lua";

// A kit, as the runtime sees one: attached after the scripting provider.
struct LateKit final : IEnginePlugin {
    EngineRuntime* rt; EngWorld* w = nullptr;
    explicit LateKit(EngineRuntime* r) : rt(r) {}
    const char* name() const override { return "LateKit"; }
    const char* version() const override { return "1"; }
    void onAttach(RuntimeContext&) override {}
    void onDetach() override {}
    void onSimulationStart(flecs::world& world) override {
        w = engInternalAcquireKitWorld(rt, world);
        const EngFieldDesc f[] = {{"x", ENG_FIELD_F32, 0, 1, 0}};
        EngComponentDesc d = ENG_INIT(EngComponentDesc);
        d.name = "late.Thing"; d.size = 4; d.align = 4; d.fields = f; d.field_count = 1;
        EngComponent c = 0;
        engRegisterComponent(w, &d, &c);
    }
    void onSimulationStop() override { engInternalReleaseKitWorld(w); w = nullptr; }
};

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("lua_components_test\n");
    const fs::path root = fs::temp_directory_path() / ("lua_components_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root / "assets/scripts");
    std::ofstream(root / "project.json") << "{\"name\":\"t\"}";
    std::ofstream(root / "assets/scripts/s.lua") << kScript;
    {
        EngineConfig cfg;
        cfg.openAssetDatabase = false; cfg.autoDetectProject = false; cfg.defaultScene = false;
        cfg.projectRoot = root;
        EngineRuntime e;
        if (!e.init(cfg, std::make_unique<HeadlessPlatform>())) { std::printf("  FAIL  no runtime\n"); return 1; }
        e.plugins().add(std::make_shared<LuaScriptPlugin>());
        e.plugins().add(std::make_shared<LateKit>(&e));
        e.attachPlugins();
        auto player = e.ctx().ecs.entity().set<Name>({"Player"}).set<Transform>({}).set<ScriptComponent>({"assets/scripts/s.lua"});
        e.ctx().ecs.entity().set<Name>({"Friend"}).set<Transform>({});
        e.startSimulation(EngineRuntime::SimMode::InPlace);

        EngWorld* w = engInternalAcquireKitWorld(&e, e.simWorld());
        CHECK(w != nullptr, "a kit's world");
        const float full[2] = {100, 100};
        const EngFieldDesc hf[] = {{"hp", ENG_FIELD_F32, 0, 1, 0}, {"max", ENG_FIELD_F32, 4, 1, 0}};
        EngComponentDesc d = ENG_INIT(EngComponentDesc);
        d.name = "game.Health"; d.size = 8; d.align = 4; d.fields = hf; d.field_count = 2; d.defaults = full;
        EngComponent health = 0, other = 0, all = 0;
        CHECK(engRegisterComponent(w, &d, &health) == ENG_OK, "game.Health");
        d.name = "game.Other"; d.flags = ENG_COMPONENT_TRANSIENT;
        CHECK(engRegisterComponent(w, &d, &other) == ENG_OK, "game.Other, never saved");
        const EngFieldDesc af[] = {
            {"flag", ENG_FIELD_BOOL32, offsetof(All, flag), 1, 0}, {"i32", ENG_FIELD_I32, offsetof(All, i32), 1, 0},
            {"u64", ENG_FIELD_U64, offsetof(All, u64), 1, 0}, {"f64", ENG_FIELD_F64, offsetof(All, f64), 1, 0},
            {"other", ENG_FIELD_ENTITY, offsetof(All, other), 1, 0}, {"v3", ENG_FIELD_VEC3, offsetof(All, v3), 1, 0},
            {"hp", ENG_FIELD_F32, offsetof(All, hp), 1, 0}, {"u8", ENG_FIELD_U8, offsetof(All, u8), 1, 0},
            {"i8", ENG_FIELD_I8, offsetof(All, i8), 1, 0}, {"i16", ENG_FIELD_I16, offsetof(All, i16), 1, 0},
            {"text", ENG_FIELD_FIXED_STRING, offsetof(All, text), sizeof All{}.text, 0},
            {"list", ENG_FIELD_F32, offsetof(All, list), 4, 0}, {"quat", ENG_FIELD_QUAT, offsetof(All, quat), 1, 0}};
        EngComponentDesc ad = ENG_INIT(EngComponentDesc);
        ad.name = "game.All"; ad.size = sizeof(All); ad.align = alignof(All); ad.fields = af; ad.field_count = 13;
        CHECK(engRegisterComponent(w, &ad, &all) == ENG_OK, "game.All: %s", engGetLastErrorMessage());
        engAddComponent(w, player.id(), health, nullptr, 0);
        engAddComponent(w, player.id(), all, nullptr, 0);
        EngChangeStream changes = 0;
        engSubscribeChanges(w, health, &changes);
        EngChange buf[8]; uint32_t n = 8;
        engReadChanges(w, changes, buf, &n);

        for (int i = 0; i < 6; ++i) e.tick(1.0f / 60.0f);
        Health h{-1, 0};
        engGetComponent(w, player.id(), health, &h, sizeof h);
        CHECK(h.hp == 0 && h.max > 40, "%d of the script's %d checks failed", (int)h.hp, (int)h.max);
        n = 8;
        CHECK(engReadChanges(w, changes, buf, &n) == ENG_OK && n >= 1, "the change stream saw Lua's writes (%u)", n);
        engUnsubscribeChanges(w, changes);
        engInternalReleaseKitWorld(w);
        e.stopSimulation();
        e.shutdown();
    }
    std::error_code ec; fs::remove_all(root, ec);
    std::printf(g_failures ? "FAILED: %d\n" : "all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
