// ── editor_play_from_test — Play from Here, Play from Selection (WO-126) ───
// The editor's session, headless, with The Last Rotor as the project's kit:
//   1. Play: no play start (engGetPlayStart NOT_FOUND); the player on the
//      area's PlayerSpawn
//   2. Play from Here: the camera's eye and the way it looks; the player's
//      eye there, falling to the floor, facing that way
//   3. Stop: the edited world and the camera as they were
//   4. Play from Selection, a plain entity: its place, facing its -Z
//   5. Play from Selection, a PlayerSpawn: its copy in the game's world, and
//      the marker's own yaw
//   6. nothing selected: no Play; the next plain Play has no play start
//   7. ENGINE_RECORD_TAKE (WO-143): Play on the game's own project leaves a
//      take at Stop, Play from Here does not; it replays where the project is not
#include "capi/eng_internal.h"
#include "editor/core/session.h"
#include "runtime/platform/headless_platform.h"
#include "runtime/runtime.h"

#include "game.h"   // the game's components, as the kit describes them

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
namespace { int g_failures = 0; }
#define CHECK(cond, ...) do {                                       \
    if (!(cond)) { std::printf("  FAIL  " __VA_ARGS__);            \
                   std::printf("  (line %d: %s)\n", __LINE__, engGetLastErrorMessage()); \
                   ++g_failures; }                                  \
    else { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); } \
} while (0)

namespace {

constexpr float kPi = 3.14159265f;

void steps(EngineRuntime& rt, uint64_t n) {
    const uint64_t until = rt.simulationTicks() + n;
    for (int guard = 0; rt.simulationTicks() < until && guard < 100000; ++guard) rt.tickNoRender(1.0f / 60.0f);
}
EngTransform transformOf(EngWorld* w, EngEntity e) {
    EngTransform t{};
    engGetComponent(w, e, engFindComponent(w, "core.Transform"), &t, sizeof t);
    return t;
}
// The yaw a body's rotation turns it by, in degrees (a turn about +Y only).
float yawDegreesOf(const EngTransform& t) { return 2.0f * std::atan2(t.rotation.y, t.rotation.w) * 180.0f / kPi; }
bool near(float a, float b, float within) { return std::fabs(a - b) <= within; }
bool sameYaw(float a, float b) {
    float d = std::fmod(a - b, 360.0f);
    if (d > 180) d -= 360;
    if (d < -180) d += 360;
    return std::fabs(d) < 0.5f;
}
void setEnv(const char* name, const std::string& value) {
#if defined(_WIN32)
    _putenv_s(name, value.c_str());   // empty: unset
#else
    if (value.empty()) unsetenv(name);
    else setenv(name, value.c_str(), 1);
#endif
}

void takeFromPlay() {
    std::printf("7. a take of Play\n");
    const fs::path root = fs::temp_directory_path() / "engine_editor_take_test";
    const fs::path file = root / "bug.take";
    fs::remove_all(root);
    fs::copy(LAST_ROTOR_PROJECT, root, fs::copy_options::recursive);
    std::ofstream(root / "project.json") << "{\"name\":\"town\",\"assetRoot\":\"assets\",\"lastScene\":\"scenes/town_square.scene\",\"kits\":["
                                          << "{\"name\":\"last_rotor\",\"module\":\"" << LAST_ROTOR_KIT << "\"}]}";
    setEnv("ENGINE_RECORD_TAKE", file.string());
    {
        EngineRuntime rt;
        EngineConfig cfg;
        cfg.projectRoot = root;
        cfg.defaultScene = false;
        cfg.openAssetDatabase = false;
        CHECK(rt.init(cfg, std::make_unique<HeadlessPlatform>()) && rt.hasProject(), "the game's project opens");
        EditorSession s(rt, nullptr);
        s.setRegistry(&rt.assetLib());
        s.init();
        s.setProject(rt.project());
        CHECK(s.runCommand(cmd::PlayFromHere) && s.playing() && !rt.takeRecording(), "Play from Here: not recorded");
        s.stop();
        CHECK(!fs::exists(file), "and no file");
        s.play();
        CHECK(rt.takeRecording(), "Play: recorded");
        EngWorld* w = engInternalAcquireKitWorld(&rt, rt.simWorld());
        CHECK(engFindEntity(w, "House") && engFindEntity(w, "Zombie"), "the scene's town and its zombies");
        engInternalReleaseKitWorld(w);
        steps(rt, 300);
        s.stop();
        rt.shutdown();
    }
    setEnv("ENGINE_RECORD_TAKE", "");
    take::Take t;
    {
        std::ifstream in(file, std::ios::binary);
        const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        std::string err;
        CHECK(take::decode(bytes.data(), bytes.size(), t, &err) && t.ticks.size() >= 300, "Stop leaves the take: %zu steps",
              t.ticks.size());
    }
    // Where the bug is looked at: the game's module, none of the project's files.
    fs::remove_all(root);
    fs::create_directories(root / "assets");
    std::ofstream(root / "project.json") << "{\"name\":\"bare\",\"assetRoot\":\"assets\",\"kits\":["
                                          << "{\"name\":\"last_rotor\",\"module\":\"" << LAST_ROTOR_KIT << "\"}]}";
    {
        EngineRuntime rt;
        EngineConfig cfg;
        cfg.projectRoot = root;
        cfg.defaultScene = false;
        cfg.openAssetDatabase = false;
        CHECK(rt.init(cfg, std::make_unique<HeadlessPlatform>()) && addProviders(rt), "a project with the module alone");
        engInternalHostLua(&rt);
        rt.attachPlugins();
        engInternalHostCModules(&rt);
        CHECK(rt.startReplay(t), "the replay starts");
        steps(rt, t.ticks.size());
        const EngineRuntime::ReplayStatus st = rt.replayStatus();
        CHECK(st.complete && st.ticksCompared == t.ticks.size() && st.firstDivergentTick == 0,
              "the recorded world at every step (%llu compared, first other %llu)", (unsigned long long)st.ticksCompared,
              (unsigned long long)st.firstDivergentTick);
        rt.stopSimulation();
        rt.shutdown();
    }
    fs::remove_all(root);
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("editor_play_from_test\n");
    const fs::path root = fs::temp_directory_path() / "engine_editor_play_from_test";
    fs::remove_all(root);
    fs::create_directories(root / "assets");
    std::ofstream(root / "project.json") << "{\"name\":\"play_from\",\"assetRoot\":\"assets\",\"kits\":["
                                          << "{\"name\":\"last_rotor\",\"module\":\"" << LAST_ROTOR_KIT << "\"}]}";
    EngineRuntime rt;
    EngineConfig cfg;
    cfg.projectRoot = root;
    cfg.defaultScene = false;
    cfg.openAssetDatabase = false;
    CHECK(rt.init(cfg, std::make_unique<HeadlessPlatform>()) && rt.hasProject(), "the project opens headless");
    EditorSession s(rt, nullptr);
    s.setRegistry(&rt.assetLib());
    s.setProjectRoot(rt.project().projectRoot);
    s.init();
    EditorState& ed = s.editor();
    flecs::world& edit = rt.ctx().ecs;

    // A first Play makes the kit's components known in the edited world.
    s.play();
    CHECK(s.playing(), "a first Play, for the kit's components");
    s.stop();

    // The area: a floor, a PlayerSpawn at (2, 0, 3) facing -X, a plain
    // lookout, and a second PlayerSpawn to choose.
    EngWorld* ew = engInternalAcquireKitWorld(&rt, edit);
    eng::World world(ew);
    const EngComponent transform = engFindComponent(ew, "core.Transform");
    const EngComponent rbc = engFindComponent(ew, "core.RigidBody");
    EngEntity floor = 0;
    engCreateEntity(ew, "Floor", &floor);
    const EngTransform ft = {{0, -0.5f, 0}, {0, 0, 0, 1}, {20, 0.5f, 20}};
    engAddComponent(ew, floor, transform, &ft, sizeof ft);
    engAddComponent(ew, floor, rbc, nullptr, 0);
    EngRigidBody rb{};
    engGetComponent(ew, floor, rbc, &rb, sizeof rb);
    rb.body_type = ENG_BODY_STATIC;
    rb.fit_to_mesh = 0;
    engSetComponent(ew, floor, rbc, &rb, sizeof rb);
    eng::Result<eng::Component<rotor::PlayerSpawn>> ps = world.component<rotor::PlayerSpawn>();
    CHECK(ps.ok(), "rotor.PlayerSpawn, known in the edited world");
    auto marker = [&](const char* name, EngVec3 at, float turnDegrees) {
        eng::Result<eng::Entity> e = world.createEntity(name);
        const float h = turnDegrees * kPi / 360.0f;
        e->add(eng::Component<EngTransform>{transform}, EngTransform{at, {0, std::sin(h), 0, std::cos(h)}, {1, 1, 1}});
        return *e;
    };
    eng::Entity start = marker("Start", {2, 0.1f, 3}, 0);
    start.add(*ps, rotor::PlayerSpawn{90});
    eng::Entity lookout = marker("Lookout", {-6, 0.1f, -6}, 180);
    eng::Entity north = marker("North", {6, 0.1f, -8}, 0);
    north.add(*ps, rotor::PlayerSpawn{-45});
    engInternalReleaseKitWorld(ew);
    AssetStorage storage{rt.ctx().assets, rt.ctx().textures, rt.ctx().materials, rt.ctx().skeletons, rt.ctx().clips};
    const std::string before = SceneSerializer::saveToString(edit, storage);

    std::printf("1. Play\n");
    s.play();
    EngWorld* w = engInternalAcquireKitWorld(&rt, rt.simWorld());
    EngPlayStart start0 = ENG_INIT(EngPlayStart);
    CHECK(s.playing() && engGetPlayStart(w, &start0) == ENG_ERROR_NOT_FOUND, "no play start: as the scene says");
    EngTransform p = transformOf(w, engFindEntity(w, "Player"));
    CHECK(near(p.position.x, 2, 0.01f) && near(p.position.z, 3, 0.01f) && sameYaw(yawDegreesOf(p), 90),
          "the player on the first PlayerSpawn, facing its 90 (%g, %g, %g)", p.position.x, p.position.z, yawDegreesOf(p));
    engInternalReleaseKitWorld(w);
    s.stop();

    std::printf("2. Play from Here\n");
    EditorCamera& cam = s.camera();
    cam.position = {5, 3, -4};
    cam.yaw = -kPi / 2;   // looking down -X
    cam.pitch = -0.3f;
    const EditorCamera camBefore = cam;
    CHECK(s.runCommand(cmd::PlayFromHere) && s.playing(), "Play from Here runs");
    w = engInternalAcquireKitWorld(&rt, rt.simWorld());
    EngPlayStart here = ENG_INIT(EngPlayStart);
    CHECK(engGetPlayStart(w, &here) == ENG_OK && here.from_camera && here.entity == 0 && near(here.position.x, 5, 1e-4f) &&
              near(here.position.y, 3, 1e-4f) && near(here.position.z, -4, 1e-4f) && sameYaw(here.yaw_degrees, 90),
          "the play start: the camera's eye, facing -X (yaw %g)", here.yaw_degrees);
    steps(rt, 90);
    p = transformOf(w, engFindEntity(w, "Player"));
    CHECK(near(p.position.x, 5, 0.05f) && near(p.position.z, -4, 0.05f) && p.position.y < 0.5f && sameYaw(yawDegreesOf(p), 90),
          "the player under the camera, on the floor, facing that way (%g, %g, %g; %g)", p.position.x, p.position.y,
          p.position.z, yawDegreesOf(p));
    engInternalReleaseKitWorld(w);

    std::printf("3. Stop\n");
    s.stop();
    CHECK(!s.playing() && SceneSerializer::saveToString(edit, storage) == before, "the edited world as it was");
    CHECK(cam.position.x == camBefore.position.x && cam.position.y == camBefore.position.y &&
              cam.position.z == camBefore.position.z && cam.yaw == camBefore.yaw && cam.pitch == camBefore.pitch,
          "and the camera where it was");

    std::printf("4. Play from Selection: a plain entity\n");
    ed.selected = flecs::entity(edit, lookout.id());
    CHECK(s.runCommand(cmd::PlayFromSelection) && s.playing(), "Play from Selection runs");
    w = engInternalAcquireKitWorld(&rt, rt.simWorld());
    EngPlayStart chosen = ENG_INIT(EngPlayStart);
    CHECK(engGetPlayStart(w, &chosen) == ENG_OK && !chosen.from_camera && chosen.entity == engFindEntity(w, "Lookout") &&
              chosen.entity != lookout.id() && sameYaw(chosen.yaw_degrees, 180),
          "the play start: the lookout's copy in the game's world, facing its -Z (yaw %g)", chosen.yaw_degrees);
    p = transformOf(w, engFindEntity(w, "Player"));
    CHECK(near(p.position.x, -6, 0.01f) && near(p.position.z, -6, 0.01f) && sameYaw(yawDegreesOf(p), 180),
          "the player at the lookout, facing its way (%g, %g; %g)", p.position.x, p.position.z, yawDegreesOf(p));
    engInternalReleaseKitWorld(w);
    s.stop();

    std::printf("5. Play from Selection: a PlayerSpawn\n");
    ed.selected = flecs::entity(edit, north.id());
    CHECK(s.runCommand(cmd::PlayFromSelection) && s.playing(), "Play from Selection runs");
    w = engInternalAcquireKitWorld(&rt, rt.simWorld());
    p = transformOf(w, engFindEntity(w, "Player"));
    CHECK(near(p.position.x, 6, 0.01f) && near(p.position.z, -8, 0.01f) && sameYaw(yawDegreesOf(p), -45),
          "the player on that spawn, facing its own -45 (%g, %g; %g)", p.position.x, p.position.z, yawDegreesOf(p));
    engInternalReleaseKitWorld(w);
    s.stop();

    std::printf("6. nothing selected\n");
    ed.selected = flecs::entity{};
    s.runCommand(cmd::PlayFromSelection);
    CHECK(!s.playing(), "no Play");
    s.play();
    w = engInternalAcquireKitWorld(&rt, rt.simWorld());
    EngPlayStart none = ENG_INIT(EngPlayStart);
    CHECK(engGetPlayStart(w, &none) == ENG_ERROR_NOT_FOUND, "and the next Play has no play start left over");
    engInternalReleaseKitWorld(w);
    s.stop();
    CHECK(SceneSerializer::saveToString(edit, storage) == before, "the edited world still as it was");

    rt.shutdown();
    takeFromPlay();
    if (!g_failures) fs::remove_all(root);
    std::printf("\neditor_play_from_test: %s\n", g_failures ? "FAIL" : "all passed");
    return g_failures ? 1 : 0;
}
