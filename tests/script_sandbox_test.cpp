// script_sandbox_test — what scripts share, and which files they open (WO-108).
//
// 1. Files. A script makes the engine open a file only inside the project, and
//    only an ordinary one: not through a link that leads out, not a device, not
//    a pipe (which blocked the game for ever), not a name Windows reads as a
//    device. Its own module the same.
// 2. Shared tables. One script cannot break Log, World, the libraries, the
//    globals or the entity methods for another, by any write, raw included;
//    scripts still make, change and share globals of their own.
// 3. What the lock costs a script's own global: a write to one is checked
//    against the engine's names, once (BUG-0176: three lookups, 5.6 times as
//    long on a loop of global writes; now about 2.2).
#include "capi/eng_internal.h"
#include "core/os/os_system.h"
#include "components/name.h"
#include "components/script_component.h"
#include "core/transform.h"
#include "plugins/lua_script_plugin.h"
#include "runtime/platform/headless_platform.h"
#include "runtime/runtime.h"
#include "runtime/scripting/script_paths.h"

#include <algorithm>
#include <utility>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <set>
#include <string>
#include <vector>
#if !defined(_WIN32)
#include <sys/stat.h>
#endif

namespace fs = std::filesystem;
static int g_failures = 0;
#define CHECK(c, ...) do { const bool ok_ = (c); std::printf(ok_ ? "  ok    " : "  FAIL  "); std::printf(__VA_ARGS__); \
                           std::printf("\n"); if (!ok_) ++g_failures; } while (0)

// Sanitizers change what a lookup costs against the rest; time only without.
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define SANDBOX_SANITIZED 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(undefined_behavior_sanitizer)
#define SANDBOX_SANITIZED 1
#endif
#endif

// Seconds for the best of five runs of `src`, in a state whose globals are
// locked as the engine locks them (lockShared: every name there now kept).
// A state with the globals locked as the engine locks them, or open.
static lua_State* globalsState(bool lock) {
    lua_State* L = luaL_newstate();
    luaL_openlibs(L);
    if (lock) {
        lua_pushglobaltable(L);
        lua_newtable(L);                                  // the engine's names
        lua_pushnil(L);
        while (lua_next(L, -3)) { lua_pop(L, 1); lua_pushvalue(L, -1); lua_pushboolean(L, 1); lua_rawset(L, -4); }
        lua_newtable(L);
        lua_pushvalue(L, -2); lua_setfield(L, -2, "__guard");
        lua_setmetatable(L, -3);
        lua_guardtable(L, -1); lua_pop(L, 1);
        lua_guardtable(L, -1); lua_pop(L, 1);
    }
    return L;
}

// The best of nine runs of `src` in each state, the two taking turns, so a
// busy machine (CI runs tests side by side) slows both alike rather than one
// state's block of runs. {open, locked} seconds; a failed run: {-1, -1}.
// The open and the locked state run the same source in turns, 15 pairs; the
// ratio is the smallest of the pairs' (locked / open). Each pair runs within a
// few milliseconds, so a slow patch of the machine slows both halves of one
// pair, not one side of the comparison: the best of each side alone, kept
// apart, read 3.7 on a Windows runner where it is 2.1 to 2.2 (2026-12-16).
// A lock that cost three lookups would be slower in every pair.
static double globalWrites(const char* src) {
    lua_State* S[2] = {globalsState(false), globalsState(true)};
    double ratio = 1e9;
    for (int k = 0; k < 15 && ratio > 0; ++k) {
        double t[2];
        for (int i = 0; i < 2; ++i) {
            const auto a = std::chrono::steady_clock::now();
            if (luaL_dostring(S[i], src) != 0) {
                std::printf("  lua: %s\n", lua_tostring(S[i], -1));
                ratio = -1;
                break;
            }
            t[i] = std::chrono::duration<double>(std::chrono::steady_clock::now() - a).count();
        }
        if (ratio > 0 && t[0] > 0) ratio = std::min(ratio, t[1] / t[0]);
    }
    lua_close(S[0]);
    lua_close(S[1]);
    return ratio;
}

static void write(const fs::path& p, const std::string& s) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << s;
}

// Plays the project with one entity per script, for `ticks`; the names of the
// entities the scripts made.
static std::set<std::string> play(const fs::path& root, const std::vector<std::string>& scripts, int ticks) {
    EngineConfig cfg;
    cfg.openAssetDatabase = false; cfg.autoDetectProject = false; cfg.defaultScene = false;
    cfg.projectRoot = root;
    std::set<std::string> made;
    EngineRuntime e;
    if (!e.init(cfg, std::make_unique<HeadlessPlatform>())) return made;
    e.plugins().add(std::make_shared<LuaScriptPlugin>());
    engInternalHostLua(&e);   // `eng` in its scripts
    e.attachPlugins();
    int i = 0;
    for (const std::string& s : scripts)
        e.ctx().ecs.entity().set<Name>({"S" + std::to_string(i++)}).set<Transform>({}).set<ScriptComponent>({s});
    e.startSimulation(EngineRuntime::SimMode::Snapshot);
    for (int t = 0; t < ticks; ++t) e.tick(1.0f / 60.0f);
    e.simWorld().each([&](const Name& n) { made.insert(n.value); });
    e.stopSimulation();
    e.shutdown();
    return made;
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("script_sandbox_test\n");
    const fs::path root = fs::temp_directory_path() /
        ("script_sandbox_" + std::to_string(engine::os::processId()) + "_" +
         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));   // two runs at once never share one
    const fs::path outside = root.string() + "_outside";
    fs::create_directories(root / ".cache");
    fs::create_directories(outside);
    write(root / "project.json", "{\"name\":\"t\"}");
    write(root / ".cache/real.cmesh", "not a mesh");
    write(outside / "secret.cmesh", "secret");

    std::printf("-- 1. which files\n");
    {
        using script_paths::refuse;
        const fs::path r = script_paths::resolved(root);           // links resolved, once
        const fs::path c = script_paths::resolved(root / ".cache");
        CHECK(refuse(r, c, "real.cmesh").empty(), "an ordinary file in the project may be opened");
        CHECK(refuse(r, c, "not/yet/there.cmesh").empty(), "so may a name that is not there yet (the load says why)");
        CHECK(!refuse({}, {}, "real.cmesh").empty(), "with no project, nothing: %s", refuse({}, {}, "real.cmesh").c_str());
        for (const char* bad : {"/etc/hosts", "\\\\server\\x", "C:/x", "file:x", "../x", "a/../../x", "a\\..\\x",
                                "NUL", "nul.cmesh", "a/COM1.txt", "LPT9", "CON .x", "aux"})
            CHECK(!refuse(r, c, bad).empty(), "'%s' is refused: %s", bad, refuse(r, c, bad).c_str());
        CHECK(!refuse(r, c, std::string_view("real.cmesh\0x", 12)).empty(), "a name with a NUL in it is refused");
        CHECK(refuse(r, c, "console.cmesh").empty() && refuse(r, c, "COM10").empty(),
              "names that only look like devices are not");
#if !defined(_WIN32)
        fs::create_symlink(outside / "secret.cmesh", c / "out.cmesh");
        fs::create_symlink("/dev/zero", c / "zero.cmesh");
        fs::create_symlink(outside, c / "dir");
        fs::create_symlink(c / "gone.cmesh", c / "dangling.cmesh");
        fs::create_symlink(c / "real.cmesh", c / "in.cmesh");
        fs::create_directories(root / "assets/scripts");
        CHECK(mkfifo((c / "pipe.cmesh").c_str(), 0600) == 0 && mkfifo((root / "assets/scripts/pipe.lua").c_str(), 0600) == 0,
              "pipes made, one a load and one a script module");
        CHECK(!refuse(r, c, "out.cmesh").empty(), "a link to a file outside is refused: %s", refuse(r, c, "out.cmesh").c_str());
        CHECK(!refuse(r, c, "dir/secret.cmesh").empty(), "so is a path through a linked folder outside");
        CHECK(!refuse(r, c, "dir/not_there.cmesh").empty() && !refuse(r, c, "dir/no/such.cmesh").empty(),
              "and a name not there yet in a linked folder outside, or below one");
        CHECK(refuse(r, c, "not_there.cmesh").empty(), "a bare name not there yet passes (and costs one lstat)");
        CHECK(!refuse(r, c, "zero.cmesh").empty(), "a link to /dev/zero is refused: %s", refuse(r, c, "zero.cmesh").c_str());
        CHECK(!refuse(r, c, "pipe.cmesh").empty(), "a pipe is refused: %s", refuse(r, c, "pipe.cmesh").c_str());
        CHECK(!refuse(r, c, "dangling.cmesh").empty(), "a link to nothing is refused");
        CHECK(!refuse(r, root, ".cache").empty(), "a folder is refused");
        CHECK(refuse(r, c, "in.cmesh").empty(), "a link that stays inside the project is fine");

        // Through Lua: a refused path raises; a pipe, as a module or a load, no
        // longer blocks the game.
        write(root / "assets/scripts/files.lua",
              "local M = {}\n"
              "local function refused(f, p) return not pcall(f, p) end\n"
              "function M:onStart()\n"
              "  if refused(eng.loadMesh, 'pipe.cmesh') then eng.createEntity('PipeRefused') end\n"
              "  if refused(eng.loadTexture, 'zero.cmesh') then eng.createEntity('ZeroRefused') end\n"
              "  if refused(eng.loadScene, 'out.cmesh') then eng.createEntity('OutRefused') end\n"
              "  if refused(eng.playSound, 'NUL.wav') then eng.createEntity('DeviceRefused') end\n"
              "  if not refused(eng.isAssetLoading, 'real.cmesh') then eng.createEntity('RealAllowed') end\n"
              "end\nreturn M\n");
#endif
    }
#if !defined(_WIN32)
    {
        const auto made = play(root, {"assets/scripts/pipe.lua", "assets/scripts/files.lua"}, 2);
        CHECK(made.count("PipeRefused") && made.count("ZeroRefused") && made.count("OutRefused") && made.count("DeviceRefused"),
              "from a script: a pipe, /dev/zero, a link out and a device name are refused");
        CHECK(made.count("RealAllowed"), "and a file of the project is not");
        CHECK(true, "a script module that is a pipe did not block the game");
    }
#endif

    std::printf("-- 2. what scripts share\n");
    write(root / "assets/scripts/bad.lua",
          "local M = {}\n"
          "local function try(f) local ok = pcall(f) if ok then eng.createEntity('BadWrote') end end\n"
          "function M:onStart()\n"
          "  Mine = 41\n"                                            // its own, removed below
          "  try(function() eng = nil end)\n"
          "  try(function() eng.log = nil end)\n"
          "  try(function() eng.findEntity = nil end)\n"
          "  try(function() math.floor = nil end)\n"
          "  try(function() string.format = nil end)\n"
          "  try(function() pairs = nil end)\n"
          "  try(function() rawset(eng, 'log', 1) end)\n"
          "  try(function() rawset(_G, 'eng', 1) end)\n"
          "  try(function() setmetatable(_G, {}) end)\n"
          "  try(function() getmetatable('').__index = nil end)\n"
          "  try(function() eng.LOG_INFO = 9 end)\n"
          "  try(function() rawset(eng, 'getComponent', nil) end)\n"
          "  try(function() local n = 0 for k, v in pairs(math) do n = n + 1 end if n < 10 then error('x') end math.pi = 3 end)\n"
          "  try(function() setmetatable(eng, nil) end)\n"
          "  try(function() table.insert(math, 1) end)\n"
          "  try(function() rawset(math, 'floor', 1) end)\n"
          "  try(function() rawset(_G, 'pairs', 1) end)\n"
          "  try(function() setmetatable(math, {__index = function() return 1 end}) end)\n"
          "  for k in pairs(_G) do pcall(function() _G[k] = nil end) end\n"   // its own go; the engine's stay
          "end\nreturn M\n");
    write(root / "assets/scripts/good.lua",
          "local M = {}\n"
          "function M:onUpdate()\n"
          "  if self.done then return end self.done = true\n"
          "  local ok = type(eng.log) == 'function' and eng.findEntity('S1') ~= 0 and math.floor(1.5) == 1\n"
          "    and string.format('%d', 3) == '3' and ('x'):rep(2) == 'xx' and type(pairs) == 'function'\n"
          "    and eng.getComponent(self.entity, 'core.Transform') ~= nil and eng.LOG_INFO == 2\n"
          "  if ok then eng.createEntity('GoodWorks') end\n"
          "  local n = 0 for k in pairs(math) do if k == 'floor' then n = n + 1 end end\n"
          "  if n == 1 then eng.createEntity('PairsLists') end\n"
          "  if getmetatable('') == 'locked' and getmetatable(_G) == 'locked'\n"
          "    and not pcall(setmetatable, eng, {}) then eng.createEntity('Locked') end\n"
          "  Shared = 1 Shared = Shared + 1 rawset(_G, 'Shared2', 3)\n"
          "  if Shared == 2 and Shared2 == 3 and Mine == nil then eng.createEntity('OwnGlobals') end\n"
          "end\nreturn M\n");
    {
        const auto made = play(root, {"assets/scripts/bad.lua", "assets/scripts/good.lua"}, 3);
        CHECK(!made.count("BadWrote"), "every write to what scripts share is refused");
        CHECK(made.count("GoodWorks"), "and another script finds eng, the libraries and its entity working");
        CHECK(made.count("PairsLists"), "pairs still lists a library");
        CHECK(made.count("Locked"), "the strings' and the globals' metatables are locked, and eng's cannot be set");
        CHECK(made.count("OwnGlobals"), "a script still makes globals of its own");
    }

#if !defined(SANDBOX_SANITIZED)
    {
        const char* loop = "for i = 1, 3e6 do own_global = i end";
        const double ratio = globalWrites(loop);
        // Fixed, 2.1 to 2.2 times; three lookups, 4.3 unoptimised and 5.6 at -O2.
        CHECK(ratio > 0 && ratio < 3.2,
              "a script's own global costs one check more to write under the lock: %.1f times as long",
              ratio);
    }
#endif

    std::error_code ec;
    fs::remove_all(root, ec);
    fs::remove_all(outside, ec);
    std::printf(g_failures ? "FAILED (%d)\n" : "PASSED\n", g_failures);
    return g_failures != 0;
}
