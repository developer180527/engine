// last_rotor_take_test — recorded sessions of The Last Rotor, replayed (WO-143).
//
// Every samples/last_rotor/takes/*.take is replayed with the game's module
// loaded as the editor loads it, and must give the recorded world at every
// step. bot.take is the first: a bot at the mouse and keyboard for 20 s.
//
// A bug report becomes a test so:
//   1. record it:  ENGINE_RECORD_TAKE=/tmp/bug.take <the editor>, Play, let it
//      go wrong, Stop. The file holds the scene, the seed and the input. A run
//      started over from a menu is not input: the take is good up to there.
//   2. put it in samples/last_rotor/takes/ under the bug's name. The replay
//      does exactly what was seen, as often as needed, under a debugger too.
//   3. fix the bug. The fixed game makes another world, so the replay now
//      differs, from the step where the bug was. Look that it is gone, then
//      bring the take up to date, and any other the change reached:
//        last_rotor_take_test --update samples/last_rotor/takes/<name>.take
//      (the same scene, seed and input, this build's results).
//   --record <file> makes bot.take again; --take <file> replays one file.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

#include "capi/eng_internal.h"
#include "core/os/os_system.h"
#include "plugins/stock_plugins.h"
#include "runtime/input/hid_keymap.h"
#include "runtime/input/input_manager.h"
#include "runtime/input/input_sources.h"
#include "runtime/platform/headless_platform.h"
#include "runtime/runtime.h"
#include "runtime/sim_hash.h"
#include "runtime/take.h"

#include "game.h"   // the game's components, as the kit describes them

namespace fs = std::filesystem;
static int g_failures = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("  FAIL  " __VA_ARGS__); std::printf("\n"); ++g_failures; } \
                           else { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); } } while (0)

namespace {

constexpr float kDt = 1.0f / 60.0f;
constexpr int kBotSteps = 1200;

fs::path makeProject() {
    const fs::path root = fs::temp_directory_path() /
                          ("engine_last_rotor_take_test_" + std::to_string(engine::os::processId()));
    fs::remove_all(root);
    fs::create_directories(root / "assets");
    std::ofstream(root / "project.json") << "{\"name\":\"last_rotor\",\"assetRoot\":\"assets\",\"kits\":["
                                         << "{\"name\":\"last_rotor\",\"module\":\"" << LAST_ROTOR_KIT << "\"}]}";
    return root;
}

bool readTake(const fs::path& file, take::Take& t) {
    std::ifstream in(file, std::ios::binary);
    const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::string err;
    const bool ok = take::decode(bytes.data(), bytes.size(), t, &err);
    if (!ok) std::printf("  %s: %s\n", file.string().c_str(), err.c_str());
    return ok;
}

bool writeTake(const fs::path& file, const take::Take& t) {
    const std::vector<uint8_t> bytes = take::encode(t);
    std::ofstream o(file, std::ios::binary);
    o.write(reinterpret_cast<const char*>(bytes.data()), (std::streamsize)bytes.size());
    o.close();
    return o.good();
}

// What the player carries: how a run is told apart from one where nothing happened.
rotor::Survivor survivor(EngineRuntime& rt) {
    rotor::Survivor s;
    s.kills = -1;
    EngWorld* w = engInternalAcquireKitWorld(&rt, rt.simWorld());
    const EngEntity p = engFindEntity(w, "Player");
    if (auto c = eng::World(w).component<rotor::Survivor>(); p && c)
        if (auto v = eng::World(w).entity(p).get(*c)) s = *v;
    engInternalReleaseKitWorld(w);
    return s;
}

// A bot at the device: whole mouse counts, W, R and the left button, as a
// hand gives them. It turns to the nearest zombie, walks in, fires when aimed.
struct Bot {
    input::ReplaySource* device;
    uint64_t stamp = 1;
    float yaw = 0, pitch = 0;
    bool walking = false, firing = false, reloading = false, first = true;

    void act(EngineRuntime& rt) {
        EngWorld* w = engInternalAcquireKitWorld(&rt, rt.simWorld());
        eng::World ew(w);
        auto tc = ew.component<EngTransform>();
        auto zc = ew.component<rotor::Zombie>();
        const EngEntity me = engFindEntity(w, "Player");
        rotor::V3 aim;
        float best = 1e9f;
        if (tc && zc && me) {
            if (auto t = ew.entity(me).get(*tc); t) {
                if (first) { yaw = 2 * std::atan2(t->rotation.y, t->rotation.w); first = false; }
                const rotor::V3 eye = rotor::v3(t->position) + rotor::V3{0, rotor::tune::kEyeHeight, 0};
                eng::Query<eng::Read<EngTransform>, eng::Read<rotor::Zombie>> q(ew, *tc, *zc);
                q.each([&](auto& b) {
                    auto at = b.template column<0>();
                    for (uint32_t i = 0; i < b.count(); ++i) {
                        const rotor::V3 d = rotor::v3(at[i].position) + rotor::V3{0, 1.1f, 0} - eye;
                        const float dist = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
                        if (dist < best) { best = dist; aim = d; }
                    }
                });
            }
        }
        auto sc = ew.component<rotor::Survivor>();
        bool walk = false, fire = false, reload = false;
        if (sc && me)
            if (auto s = ew.entity(me).get(*sc); s) reload = s->magazine == 0;
        engInternalReleaseKitWorld(w);
        if (best < 1e8f) {
            float turn = rotor::yawOf(aim) - yaw;
            while (turn > 3.14159265f) turn -= 6.2831853f;
            while (turn < -3.14159265f) turn += 6.2831853f;
            const float tilt = std::atan2(aim.y, rotor::lengthXZ(aim)) - pitch;
            const auto counts = [](float rad) {
                return (int)std::lround(std::clamp(-rad / rotor::tune::kLookRadians, -40.0f, 40.0f));
            };
            const int dx = counts(turn), dy = counts(tilt);
            yaw -= (float)dx * rotor::tune::kLookRadians;
            pitch -= (float)dy * rotor::tune::kLookRadians;
            if (dx || dy) device->addEvent({stamp++, 1, hid::EventType::MouseMotion, 0, 0, dx, dy});
            walk = best > 8;
            fire = std::fabs(turn) < 0.03f;
        }
        if (walk != walking) device->addEvent({stamp++, 2, hid::EventType::Key, 0, input::usageFromName("W"), walk ? 1 : 0, 0});
        if (fire != firing) device->addEvent({stamp++, 1, hid::EventType::Button, 0, 0, fire ? 1 : 0, 0});
        if (reload != reloading) device->addEvent({stamp++, 2, hid::EventType::Key, 0, input::usageFromName("R"), reload ? 1 : 0, 0});
        walking = walk;
        firing = fire;
        reloading = reload;
    }
};

// Replays `t`; `updated`, if given, receives the same start, seed and intents
// with the results this build gives.
void replay(EngineRuntime& rt, const std::string& name, const take::Take& t, take::Take* updated) {
    if (!rt.startReplay(t)) { CHECK(false, "%s starts", name.c_str()); return; }
    CHECK(rt.kits().isLoaded("last_rotor"), "%s: the game's module loads", name.c_str());
    if (!rt.startTakeRecording()) { CHECK(false, "%s records", name.c_str()); rt.stopSimulation(); return; }
    bool told = updated != nullptr;
    for (size_t i = 0; i < t.ticks.size(); ++i) {
        rt.tick(kDt);
        if (told || !rt.replayStatus().firstDivergentTick) continue;
        told = true;
        simhash::HashReport r;
        simhash::hashWorld(rt.simWorld(), &r);
        std::printf("  the world after step %zu, a hash for each component type:\n", i + 1);
        for (const auto& [type, h] : r.perType) std::printf("    %-28s %016llx\n", type.c_str(), (unsigned long long)h);
    }
    const EngineRuntime::ReplayStatus st = rt.replayStatus();
    const rotor::Survivor s = survivor(rt);
    rt.stopSimulation();
    std::printf("  %s: %zu steps, %s with %d killed, health %d\n", name.c_str(), t.ticks.size(),
                s.dead ? "dead" : "alive", s.kills, (int)s.health);
    const take::Take now = rt.stopTakeRecording();
    if (updated) { *updated = now; return; }
    CHECK(st.complete && st.ticksCompared == t.ticks.size(), "%s: every step was compared (%llu of %zu)", name.c_str(),
          (unsigned long long)st.ticksCompared, t.ticks.size());
#if defined(_WIN32)
    // The promise is macOS and Linux (DR-0047); here it is told, not held.
    if (st.firstDivergentTick) std::printf("  note  Windows differs from step %llu on\n", (unsigned long long)st.firstDivergentTick);
    else
#endif
    CHECK(st.firstDivergentTick == 0, "%s: the recorded world at every step (first other: %llu, in its %s)", name.c_str(),
          (unsigned long long)st.firstDivergentTick,
          st.kind == EngineRuntime::ReplayStatus::Divergence::Commands ? "commands" : "world");
    if (!st.firstDivergentTick) CHECK(take::encode(now) == take::encode(t), "%s: recorded again, the same take (--update)", name.c_str());
}

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("last_rotor_take_test: recorded sessions of The Last Rotor, replayed\n");
    const std::string mode = argc >= 3 ? argv[1] : "";
    const fs::path root = makeProject();
    {
        EngineRuntime rt;
        EngineConfig cfg;
        cfg.projectRoot = root;
        cfg.defaultScene = false;
        cfg.openAssetDatabase = false;
        if (!rt.init(cfg, std::make_unique<HeadlessPlatform>()) || !addProviders(rt)) { std::printf("  FAIL  boot\n"); return 1; }
        auto source = std::make_unique<input::ReplaySource>();
        input::ReplaySource* device = source.get();
        device->addDevice({1, hid::DeviceClass::Mouse, 0x1234, 0x5678, 42, "mouse"});
        device->addDevice({2, hid::DeviceClass::Keyboard, 0, 0, 43, "kbd"});
        rt.inputManager().initWithSource(std::move(source));
        rt.attachPlugins();
        engInternalHostCModules(&rt);

        if (mode == "--record") {
            rt.setSimSeed(0x7A4E);
            CHECK(rt.startSimulation(EngineRuntime::SimMode::Snapshot) && rt.startTakeRecording(), "recording");
            Bot bot{device};
            for (int i = 0; i < kBotSteps; ++i) { bot.act(rt); rt.tick(kDt); }
            const rotor::Survivor s = survivor(rt);
            rt.stopSimulation();
            CHECK(!rt.takeActionListChanged(), "the game declares its actions as the world starts");
            CHECK(s.kills >= 3 && !s.dead, "the bot played: %d killed, health %d", s.kills, (int)s.health);
            CHECK(writeTake(argv[2], rt.stopTakeRecording()), "wrote %s", argv[2]);
        } else if (mode == "--update") {
            take::Take t, now;
            CHECK(readTake(argv[2], t), "%s reads", argv[2]);
            if (!g_failures) replay(rt, fs::path(argv[2]).stem().string(), t, &now);
            if (!g_failures) CHECK(now.ticks.size() == t.ticks.size() && now.start == t.start && writeTake(argv[2], now), "wrote %s", argv[2]);
        } else {
            std::vector<fs::path> files;
            if (mode == "--take") files.push_back(argv[2]);
            else for (const auto& e : fs::directory_iterator(LAST_ROTOR_TAKES)) if (e.path().extension() == ".take") files.push_back(e.path());
            std::sort(files.begin(), files.end());
            CHECK(!files.empty(), "%zu take(s)", files.size());
            for (const fs::path& f : files) {
                take::Take t;
                CHECK(readTake(f, t), "%s reads", f.filename().string().c_str());
                if (!t.ticks.empty()) replay(rt, f.stem().string(), t, nullptr);
            }
        }
        rt.shutdown();
    }
    std::error_code ec;
    fs::remove_all(root, ec);
    std::printf("\nlast_rotor_take_test: %d failure(s)\n", g_failures);
    return g_failures ? 1 : 0;
}
