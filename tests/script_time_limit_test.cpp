// script_time_limit_test: a script call that runs too long is stopped (WO-108).
//
// 1. The setting: read, bounded, saved only when it is not the default.
// 2. 50 entities with one endless script cost one limit, not 50.
// 3. A short limit stops a call that the default would let finish; 0 does not.
// 4. A runtime whose script is slow but allowed is not stopped by another
//    runtime's watchdog asking for an interrupt at the same time.
// 5. The watchdog alone: many short calls around its deadline leave no request
//    behind, and its thread goes to sleep and wakes again.
// 6. BUG-0164..0166: a call that catches its own stop with a tail call
//    (`return pcall(loop)`) is stopped all the same; a script file that is a
//    binary chunk is refused; a chain of weak-keyed tables does not freeze the
//    collector where no limit reaches.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>

#include "capi/eng_internal.h"
#include "components/script_component.h"
#include "core/transform.h"
#include "components/name.h"
#include "plugins/lua_script_plugin.h"
#include "project/project_context.h"
#include "runtime/platform/headless_platform.h"
#include "runtime/runtime.h"

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
static int g_failures = 0;
#define CHECK(c, ...) do { if(!(c)){std::printf("  FAIL  " __VA_ARGS__);std::printf("\n");++g_failures;} \
                           else {std::printf("  ok    " __VA_ARGS__);std::printf("\n");} } while(0)

static double since(Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); }
static void write(const fs::path& p, const std::string& s) {
    fs::create_directories(p.parent_path());
    std::ofstream(p) << s;
}

// Plays `script` on `count` entities for `ticks`; returns the seconds it took
// and where the script said it got to (an entity called "Done").
static double play(const fs::path& root, const std::string& limit, const std::string& script,
                   int count, int ticks, bool* done) {
    fs::remove_all(root);
    write(root / "project.json", "{\"name\":\"t\"" + limit + "}");
    write(root / "assets/scripts/s.lua", script);
    EngineConfig cfg;
    cfg.openAssetDatabase = false; cfg.autoDetectProject = false; cfg.defaultScene = false;
    cfg.projectRoot = root;
    EngineRuntime e;
    if (!e.init(cfg, std::make_unique<HeadlessPlatform>())) return -1;
    e.plugins().add(std::make_shared<LuaScriptPlugin>());
    engInternalHostLua(&e);   // `eng` in its scripts
    e.attachPlugins();
    for (int i = 0; i < count; ++i)
        e.ctx().ecs.entity().set<Name>({"E" + std::to_string(i)}).set<Transform>({})
            .set<ScriptComponent>({"assets/scripts/s.lua"});
    e.startSimulation(EngineRuntime::SimMode::Snapshot);
    const auto t = Clock::now();
    for (int i = 0; i < ticks; ++i) e.tick(1.0f / 60.0f);
    const double s = since(t);
    if (done) {
        *done = false;
        e.simWorld().each([&](const Name& n) { if (n.value == "Done") *done = true; });
    }
    e.stopSimulation();
    e.shutdown();
    return s;
}

static std::atomic<int> g_flag{0};

static int dumpTo(lua_State*, const void* p, size_t n, void* out) {
    static_cast<std::string*>(out)->append(static_cast<const char*>(p), n);
    return 0;
}
// Our Lua's full collection of a chain of `n` weak-keyed tables, each key
// reachable only through the table before it, laid out in zigzag order (the
// quadratic case of settling ephemerons). Seconds; *kept gets how many entries
// survive, and *weakValuesGone whether a weak-valued table still lets go.
static double collectChain(int n, long* kept, bool* weakValuesGone) {
    lua_State* L = luaL_newstate();
    luaL_openlibs(L);
    const std::string src =
        "local N = " + std::to_string(n) + "\n"
        "local mt = {__mode = 'k'}\n"
        "local keys = {} for i = 1, N + 1 do keys[i] = {} end\n"
        "local tabs, lo, hi = {}, 1, N\n"
        "for k = 1, N do local t = setmetatable({}, mt) t[keys[k]] = keys[k + 1]\n"
        "  if k % 2 == 1 then tabs[lo] = t lo = lo + 1 else tabs[hi] = t hi = hi - 1 end end\n"
        "TABS, ROOT = tabs, keys[1]\n"
        "WV = setmetatable({}, {__mode = 'v'}) WV[1] = {}\n";
    luaL_dostring(L, src.c_str());
    const auto t = Clock::now();
    lua_gc(L, LUA_GCCOLLECT);
    const double secs = since(t);
    luaL_dostring(L, "local c = 0 for _, t in ipairs(TABS) do for _ in pairs(t) do c = c + 1 end end return c, WV[1] == nil");
    *kept = (long)lua_tointeger(L, -2);
    *weakValuesGone = lua_toboolean(L, -1);
    lua_close(L);
    return secs;
}

int main() {
    const fs::path root = fs::temp_directory_path() / ("script_time_limit_" + std::to_string(Clock::now().time_since_epoch().count()));
    const auto limitOf = [&](const char* json) {
        write(root / "p/project.json", json);
        return ProjectContext::load(root / "p").scripting.timeLimitSeconds;
    };
    CHECK(limitOf("{}") == 2.0, "the default is 2 s");
    CHECK(limitOf("{\"scripting\":{\"timeLimitSeconds\":0}}") == 0.0, "0 turns it off");
    CHECK(limitOf("{\"scripting\":{\"timeLimitSeconds\":-5}}") == 0.0, "a negative one is 0");
    CHECK(limitOf("{\"scripting\":{\"timeLimitSeconds\":1e300}}") == 86400.0, "a huge one is a day");
    CHECK(limitOf("{\"scripting\":7}") == 2.0, "a block of the wrong type is ignored");
    { limitOf("{\"scripting\":{\"timeLimitSeconds\":5}}");
      ProjectContext c = ProjectContext::load(root / "p"); c.save();
      CHECK(ProjectContext::load(root / "p").scripting.timeLimitSeconds == 5.0, "it survives a save"); }

    const std::string endless = "local M = {}\nfunction M:onUpdate() while true do end end\nreturn M\n";
    const double many = play(root / "a", ",\"scripting\":{\"timeLimitSeconds\":0.3}", endless, 50, 30, nullptr);
    CHECK(many > 0.25 && many < 3.0, "50 entities, one endless script, 0.3 s limit: %.2f s", many);

    // Most of a second of work, whatever the machine.
    const std::string slow = "local M = {}\nfunction M:onUpdate()\n"
        "  if self.ran then return end self.ran = true\n"
        "  local x = 0 for i = 1, N do x = x + i % 7 end\n"
        "  eng.createEntity('Done')\nend\nreturn M\n";
    const auto slowFor = [&](long n) { std::string s = slow; s.replace(s.find("N do"), 1, std::to_string(n)); return s; };
    long n = 1000000;   // calibrated to 0.7 s or more
    bool done = false;
    const std::string off = ",\"scripting\":{\"timeLimitSeconds\":0}";
    while (play(root / "c", off, slowFor(n), 1, 3, &done) < 0.7 && n < 4000000000L) n *= 2;
    CHECK(done, "with no limit a slow call finishes (%ld turns)", n);
    play(root / "c", ",\"scripting\":{\"timeLimitSeconds\":0.1}", slowFor(n), 1, 3, &done);
    CHECK(!done, "with a 0.1 s limit it does not");

    // A request that never goes away, from somebody else.
    { std::atomic<bool> quit{false};
      std::thread other([&] { while (!quit) { lua_requestinterrupt(1); std::this_thread::sleep_for(std::chrono::milliseconds(1)); } });
      play(root / "d", ",\"scripting\":{\"timeLimitSeconds\":600}", slowFor(n / 8), 1, 3, &done);
      quit = true; other.join(); lua_requestinterrupt(0);
      CHECK(done, "another runtime's request does not stop this one's script"); }

    // `return pcall(loop)`: the tail call returns through no check of the flag,
    // and the call ended "OK", costing the whole limit every frame.
    { const std::string tail = "local M = {}\nfunction M:onUpdate()\n"
          "  return pcall(function() while true do end end)\nend\nreturn M\n";
      const double t = play(root / "e", ",\"scripting\":{\"timeLimitSeconds\":0.2}", tail, 1, 10, nullptr);
      CHECK(t < 1.0, "a call that catches its stop in a tail call is stopped once, not every frame (10 frames: %.2f s)", t); }

    // Bytecode: Lua does not check it, so a crafted chunk crashed the game.
    { std::string chunk;
      lua_State* L = luaL_newstate();
      luaL_loadstring(L, "local M = {}\nfunction M:onStart() eng.createEntity('Done') end\nreturn M\n");
      lua_dump(L, dumpTo, &chunk, 1);
      lua_close(L);
      play(root / "f", "", chunk, 1, 3, &done);
      CHECK(chunk.size() > 4 && chunk[0] == '\x1b' && !done, "a script that is a binary chunk is not loaded"); }

    // Weak keys alone are strong: the ephemeron chain settled in quadratic time
    // in the collector's atomic step, which no limit stops.
    { long kept = 0; bool weakValuesGone = false;
      const double t = collectChain(40000, &kept, &weakValuesGone);
      CHECK(t < 1.5, "a chain of 40 000 weak-keyed tables is collected in %.2f s", t);
      CHECK(kept == 40000, "and their entries are kept, as a strong table's are (%ld)", kept);
      CHECK(weakValuesGone, "while a weak-valued table still lets its values go"); }

    { ScriptWatchdog w([](int on) { g_flag = on; });
      for (int i = 0; i < 2000; ++i) {
          ScriptWatchdog::Guard g(w, 0.0001);
          ScriptWatchdog::Guard inner(w, 100.0);   // shares the outer limit
          if (i % 200 == 0) {
              const auto t = Clock::now();
              while (!g_flag && since(t) < 5) std::this_thread::yield();
              if (!w.expired() || !g_flag) { CHECK(false, "an overrun call is noticed"); break; }
          }
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(300));
      CHECK(!g_flag, "no request is left behind");
      std::this_thread::sleep_for(std::chrono::milliseconds(1500));   // asleep
      { ScriptWatchdog::Guard g(w, 0.05);
        const auto t = Clock::now();
        while (!g_flag && since(t) < 5) std::this_thread::yield();
        CHECK(g_flag == 1, "woken again after sleeping"); }
      { ScriptWatchdog::Guard g(w, 0.001); std::this_thread::sleep_for(std::chrono::milliseconds(300)); }
    }
    CHECK(!g_flag, "nothing is wanted once it is gone");
    { ScriptWatchdog w([](int on) { g_flag = on; });
      const auto t = Clock::now();
      for (int i = 0; i < 1000000; ++i) ScriptWatchdog::Guard g(w, 2.0);
      std::printf("  a guarded call costs %.0f ns\n", since(t) * 1000); }

    fs::remove_all(root);
    std::printf(g_failures ? "FAILED (%d)\n" : "PASSED\n", g_failures);
    return g_failures != 0;
}
