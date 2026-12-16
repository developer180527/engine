// ── platform_take_test — one take, the same world on every platform (WO-143 L3)
//
// tests/fixtures/platform.take was recorded once, on one machine. Every build
// replays it and must reach the world it holds, bit for bit, at every tick:
// Jolt on the job pool (a pile of three shapes, a sensor, a kinematic body, a
// character), the scripts' maths, random numbers and number formatting, and the
// intents of a player. sim_replay_test shows a replay follows its recording;
// this shows the CPU, the compiler and the libraries do not matter.
//
// The take holds results, so a change that MEANS to alter the simulation (a
// Jolt update, a new hashed component) makes it out of date on every platform
// alike. Record it again and commit it with that change:
//
//   platform_take_test --record tests/fixtures/platform.take
//
// A failure on one platform only is the fault this test exists for. It prints
// the hash of each component type at the tick that differs; `--types <tick>`
// prints the same on a machine where it passes, and the line that differs names
// what went wrong.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

#include <flecs.h>

#include "capi/eng_internal.h"   // engInternalHostLua
#include "components/character_controller.h"
#include "components/entity_id.h"
#include "components/name.h"
#include "components/rigid_body.h"
#include "components/spinner.h"
#include "core/jobs/jobs.h"
#include "core/os/os_system.h"
#include "core/transform.h"
#include "plugins/jolt_plugin.h"
#include "plugins/lua_script_plugin.h"
#include "runtime/input/input_manager.h"
#include "runtime/input/input_sources.h"
#include "runtime/platform/headless_platform.h"
#include "runtime/runtime.h"
#include "runtime/sim_hash.h"
#include "runtime/take.h"

static int g_failures = 0;
#define CHECK(c, ...) do { if(!(c)){std::printf("  FAIL  " __VA_ARGS__);std::printf("\n");++g_failures;} \
                           else {std::printf("  ok    " __VA_ARGS__);std::printf("\n");} } while(0)

static constexpr float    kDt     = 1.0f / 60.0f;
static constexpr uint64_t kPlayer = 0x7A4E000000000002ull;
static constexpr int      kTicks  = 300;
static constexpr int      kPile   = 120;   // past 64 awake bodies Jolt steps on the pool

static const char* kConfig = R"({
  "contexts": [ { "name": "Gameplay", "actions": [
      { "name": "Fire", "type": "digital", "bindings": ["mouse:left"] },
      { "name": "Move", "type": "axis2", "bindings": ["key:W:+y","key:S:-y","key:D:+x","key:A:-x"] } ] } ]
})";

// What a game's script computes with, each result into the hashed world.
static const char* kScript = R"lua(
local M = {}
local function bytes(s)
    local h = 7
    for i = 1, #s do h = (h * 31 + s:byte(i)) % 1000003 end
    return h
end
function M:onStart() self.n, self.sum, self.seen, self.text = 0, 0.0, 7, 7 end
function M:onUpdate(dt)
    self.n = self.n + 1
    local t = self.n * dt
    self.sum = self.sum + math.sin(t * 3.1) * math.cos(t) + math.exp(-t) + math.log(1 + t) + (1 + t) ^ 1.7
             + math.atan(t, 2) + math.sqrt(t) + math.tan(t * 0.1) + math.asin(math.sin(t)) + math.fmod(t * 7, 1.3)
    self.text = (self.text * 31 + bytes(string.format("%.14g %g %.3f %a", self.sum, t, self.sum, t) .. tostring(self.sum))) % 1000003
    for _, c in ipairs(assert(eng.getContacts())) do
        self.seen = (self.seen * 31 + (c.self + 7 * c.other) % 1000003 + c.kind) % 1000003
    end
    local hit = eng.raycast{origin = {x = math.sin(t) * 2, y = 20, z = math.cos(t) * 2}, direction = {x = 0.05, y = -1, z = 0.02}, max_distance = 40}
    assert(eng.setComponent(self.entity, "core.Transform", {
        position = { x = self.sum, y = math.random() * math.random(1000), z = eng.randomFloat("platform", -1, 1) },
        scale    = { x = self.seen, y = self.text, z = hit and hit.distance or -1 },
    }))
end
return M
)lua";

// A player steered by intents, through sin and cos.
class Controller final : public IEnginePlugin {
public:
    const char* name()    const override { return "PlatformController"; }
    const char* version() const override { return "1.0.0"; }
    void onAttach(RuntimeContext&) override {}
    void onDetach() override {}
    void onSimulationStart(flecs::world&) override { m_yaw = 0.0f; }
    void onSimulationStop() override {}
    void onUpdate(flecs::world&, float) override {
        const simintent::Intent* in = m_intents->find(kPlayer);
        if (!in) return;
        m_yaw += in->lookDx * 0.0025f;
        m_commands->submit(simcmd::move::contribution(
            kPlayer, simcmd::Source::Gameplay, -std::sin(m_yaw) * 2.5f + in->moveX, -std::cos(m_yaw) * 2.5f + in->moveY,
            0.0f, simcmd::move::Mode::Additive));
    }
    void bind(simintent::Buffer* i, simcmd::Buffer* c) { m_intents = i; m_commands = c; }
private:
    simintent::Buffer* m_intents  = nullptr;
    simcmd::Buffer*    m_commands = nullptr;
    float              m_yaw      = 0.0f;
};

static std::filesystem::path makeProject() {
    const std::filesystem::path d = std::filesystem::temp_directory_path() /
                                    ("engine_platform_take_" + std::to_string(engine::os::processId()));
    std::error_code ec;
    std::filesystem::remove_all(d, ec);
    std::filesystem::create_directories(d / "assets" / "scripts" / "autorun", ec);
    // No script time limit: it is wall clock.
    std::ofstream(d / "project.json") << "{\"scripting\": {\"timeLimitSeconds\": 0}}\n";
    std::ofstream(d / "assets" / "scripts" / "autorun" / "maths.lua", std::ios::binary) << kScript;
    return d;
}

static void buildWorld(flecs::world& w) {
    const auto put = [&](const std::string& name, const Transform& t, const RigidBody& b) {
        return w.entity().set<Transform>(t).set<Name>({name}).set<RigidBody>(b);
    };
    RigidBody ground{}; ground.bodyType = PhysicsBodyType::Static; ground.halfExtent = {30.0f, 0.5f, 30.0f};
    put("floor", {{0, -0.5f, 0}, {0, 0, 0, 1}, {1, 1, 1}}, ground);
    RigidBody ramp{}; ramp.bodyType = PhysicsBodyType::Static; ramp.halfExtent = {4.0f, 0.2f, 4.0f};
    put("ramp", {{0, 1.0f, 0}, {0.17364818f, 0, 0, 0.98480775f}, {1, 1, 1}}, ramp);
    RigidBody zone{}; zone.bodyType = PhysicsBodyType::Static; zone.sensor = true; zone.halfExtent = {2.0f, 1.0f, 2.0f};
    put("zone", {{0, 1.0f, -5.0f}, {0, 0, 0, 1}, {1, 1, 1}}, zone);
    RigidBody paddle{}; paddle.bodyType = PhysicsBodyType::Kinematic; paddle.halfExtent = {3.0f, 0.4f, 0.2f};
    put("paddle", {{0, 0.5f, -6.0f}, {0, 0, 0, 1}, {1, 1, 1}}, paddle).set<Spinner>({1.3f, 0.0f});
    for (int i = 0; i < kPile; ++i) {
        RigidBody b{};
        b.shape = i % 3 == 0 ? PhysicsShape::Box : i % 3 == 1 ? PhysicsShape::Sphere : PhysicsShape::Capsule;
        b.halfExtent = {0.25f, 0.3f, 0.2f}; b.radius = 0.25f; b.halfHeight = 0.2f;
        b.mass = 0.5f + (float)(i % 7) * 0.3f; b.restitution = (float)(i % 5) * 0.15f; b.friction = 0.2f + (float)(i % 4) * 0.2f;
        put("body_" + std::to_string(i),
            {{(float)(i % 5) * 0.55f - 1.1f, 2.5f + (float)(i / 25) * 0.7f, (float)((i / 5) % 5) * 0.55f - 1.1f},
             {0.0f, 0.38268343f, 0.0f, 0.92387953f}, {1, 1, 1}}, b);
    }
    w.entity().set<Transform>({{0, 1.0f, 6.0f}, {0, 0, 0, 1}, {1, 1, 1}}).set<Name>({"player"})
              .set<CharacterController>({}).set<EntityId>({kPlayer});
}

static void printTypes(EngineRuntime& engine, uint64_t tick) {
    simhash::HashReport r;
    const uint64_t total = simhash::hashWorld(engine.simWorld(), &r);
    std::printf("  tick %llu, world %016llx\n", (unsigned long long)tick, (unsigned long long)total);
    for (const auto& [name, h] : r.perType) std::printf("    %-28s %016llx\n", name.c_str(), (unsigned long long)h);
}

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const bool record = argc >= 3 && !std::strcmp(argv[1], "--record");
    const uint64_t typesAt = argc >= 3 && !std::strcmp(argv[1], "--types") ? std::strtoull(argv[2], nullptr, 10) : 0;
    const std::filesystem::path file = record ? argv[2] : PLATFORM_TAKE;
    std::printf("platform_take_test — one take, the same world on every platform\n");

    const std::filesystem::path project = makeProject();
    EngineConfig cfg;
    cfg.openAssetDatabase = false;
    cfg.autoDetectProject = false;
    cfg.defaultScene      = false;
    cfg.projectRoot       = project;
    EngineRuntime engine;
    if (!engine.init(cfg, std::make_unique<HeadlessPlatform>())) { std::printf("  FAIL  engine init\n"); return 1; }
    auto source = std::make_unique<input::ReplaySource>();
    input::ReplaySource* device = source.get();
    device->addDevice({1, hid::DeviceClass::Mouse, 0x1234, 0x5678, 42, "mouse"});
    device->addDevice({2, hid::DeviceClass::Keyboard, 0, 0, 43, "kbd"});
    engine.inputManager().initWithSource(std::move(source));
    engine.inputManager().loadConfigText(kConfig);
    engine.actionSet().declare("Fire");
    engine.actionSet().declare("Move");
    engine.setLocalController(kPlayer);
    engine.plugins().add(std::make_shared<JoltPlugin>());
    engInternalHostLua(&engine);
    engine.plugins().add(std::make_shared<LuaScriptPlugin>());
    auto player = std::make_shared<Controller>();
    player->bind(&engine.intents(), &engine.commands());
    engine.plugins().add(player);
    engine.attachPlugins();

    if (record) {
        buildWorld(engine.simWorld());
        engine.setSimSeed(0x143);
        CHECK(engine.startSimulation(EngineRuntime::SimMode::Snapshot) && engine.startTakeRecording(), "recording");
        uint64_t stamp = 1;
        for (int t = 0; t < kTicks; ++t) {
            device->addEvent({stamp++, 1, hid::EventType::MouseMotion, 0, 0, ((t / 25) % 2) ? -9 : 11, 2});
            engine.tick(kDt);
        }
        engine.stopSimulation();
        const std::vector<uint8_t> bytes = take::encode(engine.stopTakeRecording());
        std::ofstream o(file, std::ios::binary);
        o.write(reinterpret_cast<const char*>(bytes.data()), (std::streamsize)bytes.size());
        o.close();
        CHECK(o.good(), "wrote %zu bytes to %s", bytes.size(), file.string().c_str());
    } else {
        std::ifstream in(file, std::ios::binary);
        const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        take::Take t; std::string err;
        const bool read = take::decode(bytes.data(), bytes.size(), t, &err);
        CHECK(read, "the committed take reads (%zu bytes) %s", bytes.size(), err.c_str());
        if (read && engine.startReplay(t)) {
            const uint64_t jobs = jobs::stats().jobsRun;
            bool told = false;
            for (size_t i = 0; i < t.ticks.size(); ++i) {
                engine.tick(kDt);
                const bool diverged = engine.replayStatus().firstDivergentTick != 0;
                if ((diverged && !told) || i + 1 == typesAt) printTypes(engine, i + 1);
                told |= diverged;
            }
            const EngineRuntime::ReplayStatus st = engine.replayStatus();
            CHECK(st.complete && st.ticksCompared == (uint64_t)kTicks, "every tick was compared (%llu of %d)",
                  (unsigned long long)st.ticksCompared, kTicks);
#if defined(_WIN32)
            // The promise is macOS and Linux (DR-0047); here it is told, not held.
            if (st.firstDivergentTick) std::printf("  note  Windows differs from tick %llu on\n", (unsigned long long)st.firstDivergentTick);
            else
#endif
            CHECK(st.firstDivergentTick == 0, "the world is the recorded one at every tick (first other: %llu, in its %s)",
                  (unsigned long long)st.firstDivergentTick,
                  st.kind == EngineRuntime::ReplayStatus::Divergence::Commands ? "commands" : "world");
            CHECK(jobs::stats().jobsRun - jobs > (uint64_t)kTicks * 10, "physics ran on the pool (%llu jobs)",
                  (unsigned long long)(jobs::stats().jobsRun - jobs));
            engine.stopSimulation();
        } else {
            CHECK(false, "the replay starts");
        }
    }
    engine.shutdown();
    std::error_code ec;
    std::filesystem::remove_all(project, ec);
    std::printf("\nplatform_take_test: %d failure(s)\n", g_failures);
    return g_failures ? 1 : 0;
}
