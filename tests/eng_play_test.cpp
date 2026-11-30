// ── eng_play_test — the calls a kit makes beyond the world (WO-096 part 2) ───
//
// A floor (set up through engine internals, since a rigid body is not a C
// component yet) and a character made through the C API, stepped with
// engStepWithDelta. Everything else is the C API, called from a C system each
// fixed step, as a kit calls it:
//   - a batched raycast hits the floor, misses past it, and misses for a ray of
//     zero direction or length;
//   - a character walks, two contributions in one step add up, and it jumps
//     when grounded (core.CharacterController's `grounded`);
//   - an entity with no CharacterController is refused, a stale one too;
//   - debug draw reaches the frame's collector;
//   - an action reads pressed and held from the live device, an axis its
//     value, an unknown action as up, and a short EngActionState is written
//     only up to its struct_size;
//   - engLog lines reach the engine's log under the kit's category;
//   - a sound reaches the host's audio service, and with none plays nothing
//     and still succeeds;
//   - a path goes around a wall on a navigation mesh, is cut at the caller's
//     capacity, and with no mesh is empty;
//   - a built-in mesh's handle is the primitive library's, and a headless
//     host without them says so;
//   - an animation plays, loops and reports its length through the host's
//     animation service, and one that cannot play is NOT_FOUND;
//   - a material loads by its authored name, the same handle twice.
#include <eng/engine.h>

#include "capi/eng_internal.h"
#include "components/entity_id_util.h"
#include "components/mesh_renderer.h"
#include "components/rigid_body.h"
#include "core/debug_draw.h"
#include "core/logger.h"
#include "core/transform.h"
#include "render/primitive_library.h"
#include "runtime/scripting/script_services.h"
#include "runtime/services/nav_service.h"
#include "runtime/services/asset_service.h"
#include "render/asset_registry.h"
#include "render/material_registry.h"
#include "render/texture_registry.h"

#include <assetlib/material_asset.h>
#include <filesystem>
#include "runtime/input/input_manager.h"
#include "runtime/input/input_sources.h"
#include "runtime/runtime.h"
#include "runtime/runtime_context.h"
#include "runtime/scripting/script_host.h"

#include <flecs.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

static int g_failures = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("  FAIL  " __VA_ARGS__); std::printf("  (line %d: %s)\n", __LINE__, engGetLastErrorMessage()); ++g_failures; } \
                           else { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); } } while (0)

static constexpr double kDt = 1.0 / 60.0;

// What the system does each fixed step, set by the test between runs.
struct Steer {
    EngEntity who = 0;
    int calls = 0;          // engMoveCharacter calls per step
    float vx = 0.0f;        // each call's x velocity
    bool jump = false;      // one jump, then cleared
    EngResult last = ENG_OK;
};

static void steer(const EngSystemContext* c, const EngQueryBatch*) {
    Steer* s = static_cast<Steer*>(c->user);
    if (!s->who) return;
    for (int i = 0; i < s->calls; ++i) s->last = engMoveCharacter(c->world, s->who, s->vx, 0.0f);
    if (s->jump) {
        s->last = engJumpCharacter(c->world, s->who, 6.0f);
        s->jump = false;
    }
}

// What a kit's sound calls reach, standing in for the audio plugin.
struct FakeAudio final : IAudioService {
    std::string last;
    float at[3] = {0, 0, 0};
    uint32_t next = 41, stopped = 0;
    uint32_t play(const char* p) override { last = p; return ++next; }
    uint32_t playAt(const char* p, float x, float y, float z) override {
        last = p; at[0] = x; at[1] = y; at[2] = z;
        return ++next;
    }
    void stop(uint32_t h) override { stopped = h; }
};

// What a kit's animation calls reach, standing in for the animator.
struct FakeAnim final : IAnimService {
    flecs::entity_t who = 0;
    std::string clip;
    float fade = -1.0f, length = 0.0f;
    bool looping = false;
    bool play(flecs::world&, flecs::entity_t e, const char* c, float f) override {
        if (std::string(c) == "missing.fbx") return false;
        who = e; clip = c; fade = f; length = 2.5f;
        return true;
    }
    void setSpeed(flecs::world&, flecs::entity_t, float) override {}
    void setLooping(flecs::world&, flecs::entity_t, bool l) override { looping = l; }
    void setPlaying(flecs::world&, flecs::entity_t, bool) override {}
    bool isPlaying(flecs::world&, flecs::entity_t) const override { return length > 0.0f; }
    float time(flecs::world&, flecs::entity_t) const override { return 0.0f; }
    float duration(flecs::world&, flecs::entity_t) const override { return length; }
};

static void steps(EngEngine* e, int n) {
    for (int i = 0; i < n; ++i) {
        EngStepInfo info = ENG_INIT(EngStepInfo);
        if (engStepWithDelta(e, kDt, &info) != ENG_OK) {
            std::printf("  FAIL  engStepWithDelta: %s\n", engGetLastErrorMessage());
            ++g_failures;
            return;
        }
    }
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("eng_play_test\n");

    EngEngineDesc ed = ENG_INIT(EngEngineDesc);
    ed.api_version = ENG_API_VERSION;
    ed.app_name = "eng_play_test";
    EngEngine* engine = nullptr;
    EngWorld* world = nullptr;
    CHECK(engCreateEngine(&ed, &engine) == ENG_OK && engCreateWorld(engine, nullptr, &world) == ENG_OK, "an engine and its world");
    EngineRuntime* rt = engInternalRuntime(engine);
    flecs::world& w = rt->simWorld();

    // The floor, its top at y = 0.
    RigidBody floorBody{};
    floorBody.bodyType = PhysicsBodyType::Static;
    floorBody.halfExtent = {50.0f, 0.5f, 50.0f};
    flecs::entity floor = w.entity("floor").set<Transform>({{0, -0.5f, 0}, {0, 0, 0, 1}, {1, 1, 1}}).set<RigidBody>(floorBody);

    // The character, through the C API, with a stable id as a scene gives one:
    // a move is then a contribution, composed with others in the same step.
    const EngComponent transform = engFindComponent(world, "core.Transform");
    const EngComponent controller = engFindComponent(world, "core.CharacterController");
    EngEntity hero = 0;
    engCreateEntity(world, "Hero", &hero);
    EngTransform t = {{0, 1.0f, 0}, {0, 0, 0, 1}, {1, 1, 1}};
    engAddComponent(world, hero, transform, &t);
    EngCharacterController cc{};
    engAddComponent(world, hero, controller, nullptr);
    engGetComponent(world, hero, controller, &cc, sizeof cc);
    cc.foot_offset = 0.9f;
    engSetComponent(world, hero, controller, &cc, sizeof cc);
    ensureEntityId(flecs::entity(w, hero));

    Steer s;
    EngSystemDesc sd = ENG_INIT(EngSystemDesc);
    sd.phase = ENG_PHASE_FIXED_UPDATE;
    sd.name = "test.steer";
    sd.fn = steer;
    sd.user = &s;
    EngSystem sys = 0;
    CHECK(engCreateSystem(world, &sd, &sys) == ENG_OK, "a fixed-step system that steers");

    steps(engine, 60);   // a second: the character settles on the floor
    engGetComponent(world, hero, controller, &cc, sizeof cc);
    CHECK(cc.grounded == 1, "the character stands on the floor (grounded, through core.CharacterController)");

    std::printf("-- rays --\n");
    EngRay rays[4];
    std::memset(rays, 0, sizeof rays);
    rays[0] = {{10, 5, 10}, {0, -2, 0}, 20.0f};    // straight down onto the floor (direction not unit)
    rays[1] = {{10, 5, 10}, {0, 1, 0}, 20.0f};     // up: nothing there
    rays[2] = {{10, 5, 10}, {0, 0, 0}, 20.0f};     // no direction
    rays[3] = {{10, 5, 10}, {0, -1, 0}, 0.0f};     // no length
    EngRayHit hits[4];
    CHECK(engRaycast(world, rays, 4, hits) == ENG_OK, "four rays in one call");
    CHECK(hits[0].hit && hits[0].entity == floor.id() && std::fabs(hits[0].point.y) < 1e-3f &&
          std::fabs(hits[0].normal.y - 1.0f) < 1e-3f && std::fabs(hits[0].distance - 5.0f) < 1e-3f,
          "down: the floor, at y 0, facing up, 5 away (%g)", hits[0].distance);
    CHECK(!hits[1].hit && hits[1].entity == 0 && hits[1].distance == 0.0f, "up: a miss, all zero");
    CHECK(!hits[2].hit && !hits[3].hit, "no direction, or no length: a miss");
    CHECK(engRaycast(world, rays, 0, nullptr) == ENG_OK, "no rays: fine");
    CHECK(engRaycast(world, nullptr, 1, hits) == ENG_ERROR_INVALID_ARGUMENT, "rays NULL with a count: refused");

    std::printf("-- characters --\n");
    EngTransform before{};
    engGetComponent(world, hero, transform, &before, sizeof before);
    s.who = hero;
    s.calls = 1;
    s.vx = 2.0f;
    steps(engine, 30);
    EngTransform mid{};
    engGetComponent(world, hero, transform, &mid, sizeof mid);
    const float one = mid.position.x - before.position.x;
    CHECK(s.last == ENG_OK && one > 0.5f, "one walk at 2 m/s for half a second: %.3f m", one);
    s.calls = 2;
    s.vx = 1.0f;
    steps(engine, 30);
    EngTransform after{};
    engGetComponent(world, hero, transform, &after, sizeof after);
    const float two = after.position.x - mid.position.x;
    CHECK(std::fabs(two - one) < 0.05f * one, "two walks at 1 m/s in each step add up to the same: %.3f m", two);
    s.calls = 0;
    steps(engine, 10);
    engGetComponent(world, hero, transform, &before, sizeof before);
    s.jump = true;
    steps(engine, 10);
    engGetComponent(world, hero, transform, &after, sizeof after);
    CHECK(s.last == ENG_OK && after.position.y > before.position.y + 0.3f, "a jump from the ground: up %.3f m",
          after.position.y - before.position.y);
    CHECK(engMoveCharacter(world, floor.id(), 1, 0) == ENG_ERROR_REFUSED && std::strstr(engGetLastErrorMessage(), "CharacterController"),
          "the floor is not a character: refused (%s)", engGetLastErrorMessage());
    CHECK(engJumpCharacter(world, hero, std::nanf("")) == ENG_ERROR_INVALID_ARGUMENT, "a speed that is not a number: refused");
    EngEntity gone = 0;
    engCreateEntity(world, nullptr, &gone);
    engDestroyEntity(world, gone);
    CHECK(engMoveCharacter(world, gone, 1, 0) == ENG_ERROR_STALE_HANDLE, "a destroyed entity: refused");

    std::printf("-- debug draw --\n");
    dbg::DebugDraw* draw = rt->ctx().scriptHost ? rt->ctx().scriptHost->debugDraw() : nullptr;
    CHECK(draw != nullptr, "the frame has a debug-draw collector");
    if (draw) {
        const size_t n0 = draw->vertices().size();
        CHECK(engDrawLine(world, {0, 0, 0}, {1, 2, 3}, {1, 0.5f, 0}) == ENG_OK, "a line");
        CHECK(draw->vertices().size() == n0 + 2 && draw->vertices()[n0 + 1].x == 1.0f &&
              draw->vertices()[n0 + 1].z == 3.0f && draw->vertices()[n0].color.r == 255 && draw->vertices()[n0].color.g == 128,
              "reaches the collector: two vertices, its end and its colour");
        CHECK(engDrawSphere(world, {0, 1, 0}, 0.5f, {1, 1, 1}) == ENG_OK &&
              engDrawBox(world, {0, 1, 0}, {1, 1, 1}, {0, 1, 0}) == ENG_OK && draw->vertices().size() > n0 + 2,
              "a sphere and a box too");
        CHECK(engDrawSphere(world, {0, 0, 0}, -1.0f, {1, 1, 1}) == ENG_ERROR_INVALID_ARGUMENT, "a negative radius is refused");
    }

    std::printf("-- the log --\n");
    {
        const uint64_t at = elog::written();
        std::string cat = "TestKit";
        engLog(ENG_LOG_WARN, cat.c_str(), "a kit's warning");
        cat.assign("XXXXXXX");   // the category need not outlive the call
        elog::Entry e{};
        bool found = false;
        for (uint64_t q = at; q < elog::written(); ++q)
            if (elog::read(q, e) && std::strcmp(e.msg, "a kit's warning") == 0) { found = true; break; }
        CHECK(found && e.level == elog::Level::Warning && e.cat && std::strcmp(e.cat, "TestKit") == 0,
              "a warning under the kit's category, which was copied (%s)", found && e.cat ? e.cat : "not found");
        engLog(ENG_LOG_INFO, nullptr, nullptr);   // nothing, and no crash
    }

    std::printf("-- cursor --\n");
    CHECK(engSetCursorCaptured(world, ENG_TRUE) == ENG_OK && engIsCursorCaptured(world) == ENG_TRUE, "captured");
    CHECK(engSetCursorCaptured(world, ENG_FALSE) == ENG_OK && engIsCursorCaptured(world) == ENG_FALSE, "and freed");

    std::printf("-- input --\n");
    {
        input::InputManager& in = rt->inputManager();
        auto src = std::make_unique<input::ReplaySource>();
        src->addDevice({3, hid::DeviceClass::Keyboard, 0, 0, 110, "kbd"});
        src->addEvent({1000000ull, 3, hid::EventType::Key, 0, 0x2C, 1, 0});   // Space down
        src->addEvent({1000000ull, 3, hid::EventType::Key, 0, 0x1A, 1, 0});   // W down
        in.initWithSource(std::move(src));
        CHECK(in.loadConfigText(R"({"contexts":[{"name":"Gameplay","actions":[
                {"name":"Jump","type":"digital","bindings":["key:Space"]},
                {"name":"Move","type":"axis2","bindings":["key:W:+y","key:S:-y","key:D:+x","key:A:-x"]}]}]})"),
              "an input.json with Jump and Move");
        in.pump();
        in.beginTick(5000000ull);
        EngActionState a = ENG_INIT(EngActionState);
        CHECK(engGetActionState(world, "Jump", &a) == ENG_OK && a.held && a.pressed && !a.released,
              "Jump: held and pressed this step");
        a = ENG_INIT(EngActionState);
        CHECK(engGetActionState(world, "Move", &a) == ENG_OK && a.x == 0.0f && a.y == 1.0f, "Move: forward (%g, %g)", a.x, a.y);
        a = ENG_INIT(EngActionState);
        CHECK(engGetActionState(world, "Dance", &a) == ENG_OK && !a.held && !a.pressed && a.x == 0.0f,
              "an action input.json does not name: up and at rest");
        struct { EngActionState s; uint32_t canary; } shortOne;
        std::memset(&shortOne, 0xEE, sizeof shortOne);
        shortOne.s.struct_size = 8;   // an older caller's struct: struct_size and held
        CHECK(engGetActionState(world, "Jump", &shortOne.s) == ENG_OK && shortOne.s.struct_size == 8 && shortOne.s.held == ENG_TRUE &&
              shortOne.s.pressed == 0xEEEEEEEEu && shortOne.canary == 0xEEEEEEEEu,
              "a struct_size of 8: held written, nothing past it");
        CHECK(engGetActionState(world, "Jump", nullptr) == ENG_ERROR_INVALID_ARGUMENT, "out NULL: refused");
        float dx = 9, dy = 9;
        CHECK(engReadLookDelta(world, &dx, &dy) == ENG_OK && dx == 0.0f && dy == 0.0f, "no mouse movement: a look delta of zero");
    }

    std::printf("-- sound --\n");
    {
        ScriptHost* host = rt->ctx().scriptHost;
        EngSound none = 7;
        CHECK(engPlaySound(world, "pistol.wav", &none) == ENG_OK && none == 0,
              "no audio in this host: it plays nothing, and succeeds (sound 0)");
        FakeAudio audio;
        host->setAudioService(&audio);
        EngSound a = 0, b = 0;
        CHECK(engPlaySound(world, "pistol.wav", &a) == ENG_OK && a == 42 && audio.last == "pistol.wav",
              "with audio: the host's service plays it (sound %u)", a);
        CHECK(engPlaySoundAt(world, "impact.wav", {1, 2, 3}, &b) == ENG_OK && b == 43 && audio.last == "impact.wav" &&
                  audio.at[0] == 1.0f && audio.at[2] == 3.0f,
              "heard from a place");
        CHECK(engStopSound(world, a) == ENG_OK && audio.stopped == a, "and stopped");
        CHECK(engPlaySound(world, "x.wav", nullptr) == ENG_OK, "out may be NULL");
        CHECK(engPlaySound(world, "", &a) == ENG_ERROR_INVALID_ARGUMENT && a == 0, "an empty path is refused");
        CHECK(engPlaySoundAt(world, "x.wav", {std::nanf(""), 0, 0}, nullptr) == ENG_ERROR_INVALID_ARGUMENT,
              "a position that is not a number is refused");
        host->setAudioService(nullptr);
    }

    std::printf("-- navigation --\n");
    {
        ScriptHost* host = rt->ctx().scriptHost;
        EngVec3 pts[16];
        uint32_t n = 99;
        CHECK(engNavReady(world) == ENG_FALSE, "no navigation mesh in this host");
        CHECK(engNavFindPath(world, {-8, 0, -8}, {8, 0, 8}, pts, 16, &n) == ENG_OK && n == 0, "so no path: 0 points");
        EngVec3 snapped{};
        CHECK(engNavProject(world, {0, 1, 0}, &snapped) == ENG_ERROR_NOT_FOUND, "and nothing projects");

        // A floor with a wall across most of it, a gap at x 2 to 10.
        std::vector<float> verts = {-10, 0, -10, 10, 0, -10, 10, 0, 10, -10, 0, 10};
        std::vector<int> tris = {0, 2, 1, 0, 3, 2};
        const float x0 = -10, y0 = 0, z0 = -0.5f, x1 = 2, y1 = 3, z1 = 0.5f;
        const int b = (int)verts.size() / 3;
        const float corners[8][3] = {{x0, y0, z0}, {x1, y0, z0}, {x1, y0, z1}, {x0, y0, z1},
                                     {x0, y1, z0}, {x1, y1, z0}, {x1, y1, z1}, {x0, y1, z1}};
        for (const auto& c : corners) verts.insert(verts.end(), {c[0], c[1], c[2]});
        const int faces[12][3] = {{0, 1, 2}, {0, 2, 3}, {4, 6, 5}, {4, 7, 6}, {0, 4, 5}, {0, 5, 1},
                                  {1, 5, 6}, {1, 6, 2}, {2, 6, 7}, {2, 7, 3}, {3, 7, 4}, {3, 4, 0}};
        for (const auto& f : faces) tris.insert(tris.end(), {b + f[0], b + f[1], b + f[2]});
        nav::NavService nav;
        CHECK(nav.build(verts.data(), (int)verts.size() / 3, tris.data(), (int)tris.size() / 3), "a navigation mesh, baked");
        host->setNavService(&nav);
        CHECK(engNavReady(world) == ENG_TRUE, "ready");
        CHECK(engNavFindPath(world, {-8, 0, -8}, {8, 0, 8}, pts, 16, &n) == ENG_OK && n >= 3,
              "a path from one side of the wall to the other: %u points", n);
        bool throughGap = false;
        for (uint32_t i = 0; i < n; ++i)
            if (pts[i].x >= 1.5f && std::fabs(pts[i].z) < 1.5f) throughGap = true;
        CHECK(throughGap && std::fabs(pts[n - 1].x - 8.0f) < 0.5f && std::fabs(pts[n - 1].z - 8.0f) < 0.5f,
              "around the wall, through the gap, ending at the target (%g, %g)", pts[n - 1].x, pts[n - 1].z);
        struct { EngVec3 p[2]; float canary; } two;
        two.canary = 123.0f;
        uint32_t m = 0;
        CHECK(engNavFindPath(world, {-8, 0, -8}, {8, 0, 8}, two.p, 2, &m) == ENG_OK && m == 2 && two.canary == 123.0f,
              "a capacity of 2: two points, nothing written past them");
        CHECK(engNavProject(world, {3, 1, 3}, &snapped) == ENG_OK && snapped.y < 1.0f, "a point above the floor projects onto it");
        CHECK(engNavFindPath(world, {0, 0, 0}, {1, 0, 1}, nullptr, 4, &m) == ENG_ERROR_INVALID_ARGUMENT,
              "points NULL with a capacity: refused");
        host->setNavService(nullptr);
    }

    std::printf("-- built-in meshes --\n");
    {
        uint32_t mesh = 7;
        CHECK(engGetPrimitiveMesh(world, ENG_PRIMITIVE_SPHERE, &mesh) == ENG_ERROR_UNSUPPORTED && mesh == 0,
              "a headless host has no meshes: unsupported, and 0");
        // Built with no GPU device it is a registry entry and no buffers,
        // which is all a handle needs (runtime_boot.cpp).
        rt->primitives().init(rt->ctx().assets);
        uint32_t cube = 0, plane = 0, sphere = 0;
        CHECK(engGetPrimitiveMesh(world, ENG_PRIMITIVE_CUBE, &cube) == ENG_OK &&
                  engGetPrimitiveMesh(world, ENG_PRIMITIVE_PLANE, &plane) == ENG_OK &&
                  engGetPrimitiveMesh(world, ENG_PRIMITIVE_SPHERE, &sphere) == ENG_OK,
              "with them: each of the three");
        CHECK(sphere == rt->primitives().sphere().id && cube == rt->primitives().cube().id &&
                  plane == rt->primitives().plane().id && sphere && sphere != cube,
              "the primitive library's own handles (sphere %u)", sphere);
        EngEntity spark = 0;
        engCreateEntity(world, "spark", &spark);
        const EngComponent mr = engFindComponent(world, "core.MeshRenderer");
        EngMeshRenderer r{sphere, 0};
        CHECK(engAddComponent(world, spark, mr, &r) == ENG_OK &&
                  flecs::entity(w, spark).get<MeshRenderer>().mesh == rt->primitives().sphere(),
              "on a MeshRenderer, it is the engine's sphere");
        CHECK(engGetPrimitiveMesh(world, 3, &mesh) == ENG_ERROR_INVALID_ARGUMENT, "a primitive that is not one: refused");
    }

    std::printf("-- animation --\n");
    {
        ScriptHost* host = rt->ctx().scriptHost;
        EngEntity zombie = 0;
        engCreateEntity(world, "zombie", &zombie);
        CHECK(engPlayAnimation(world, zombie, "walk.fbx", 0.0f) == ENG_ERROR_NOT_FOUND && engGetAnimationDuration(world, zombie) == 0.0f,
              "no animator in this host: it cannot play, and the length is 0");
        FakeAnim anim;
        host->setAnimService(&anim);
        CHECK(engPlayAnimation(world, zombie, "walk.fbx", 0.2f) == ENG_OK && anim.who == zombie && anim.clip == "walk.fbx" &&
                  anim.fade == 0.2f,
              "with one: the clip plays on the entity, with its fade");
        CHECK(engSetAnimationLooping(world, zombie, ENG_TRUE) == ENG_OK && anim.looping, "looping");
        CHECK(engGetAnimationDuration(world, zombie) == 2.5f, "and its length (%g)", engGetAnimationDuration(world, zombie));
        CHECK(engPlayAnimation(world, zombie, "missing.fbx", 0.0f) == ENG_ERROR_NOT_FOUND && std::strstr(engGetLastErrorMessage(), "missing.fbx"),
              "a clip that does not play: NOT_FOUND, naming it");
        CHECK(engPlayAnimation(world, zombie, "walk.fbx", -1.0f) == ENG_ERROR_INVALID_ARGUMENT, "a negative fade is refused");
        EngEntity gone = 0;
        engCreateEntity(world, nullptr, &gone);
        engDestroyEntity(world, gone);
        CHECK(engPlayAnimation(world, gone, "walk.fbx", 0.0f) == ENG_ERROR_STALE_HANDLE, "a destroyed entity too");
        host->setAnimService(nullptr);
    }

    std::printf("-- materials --\n");
    {
        namespace fs = std::filesystem;
        const fs::path root = fs::temp_directory_path() / "engine_eng_play_test_materials";
        std::error_code ec;
        fs::remove_all(root, ec);
        fs::create_directories(root / ".cache" / "materials", ec);
        assetlib::MaterialAsset m;
        m.name = "zombie_sickly";
        m.shaderName = "standard";
        m.uniforms.push_back({"u_params", {0.0f, 0.5f, 0.0f, 0.0f}});
        CHECK(assetlib::saveMaterial(m, root / ".cache" / "materials" / "a-uuid.cooked"), "a cooked material named zombie_sickly");
        AssetRegistry meshes;
        TextureRegistry textures;
        MaterialRegistry materials;
        AssetService svc({meshes, textures, materials});
        svc.setProjectRoot(root);
        ScriptHost* host = rt->ctx().scriptHost;
        host->setAssetService(&svc);
        uint32_t mat = 0, again = 0, none = 7;
        CHECK(engLoadMaterial(world, "zombie_sickly", &mat) == ENG_OK && mat && engLoadMaterial(world, "zombie_sickly", &again) == ENG_OK &&
                  again == mat,
              "loaded by name, the same handle twice (%u)", mat);
        CHECK(engLoadMaterial(world, "rust", &none) == ENG_ERROR_NOT_FOUND && none == 0, "a name the project has not: NOT_FOUND, and 0");
        CHECK(engLoadMaterial(world, "", &none) == ENG_ERROR_INVALID_ARGUMENT, "an empty name is refused");
        host->setAssetService(nullptr);
        fs::remove_all(root, ec);
    }

    engDestroySystem(world, sys);
    engDestroyWorld(world);
    engDestroyEngine(engine);
    std::printf(g_failures ? "\nFAILED: %d\n" : "\nall passed\n", g_failures);
    return g_failures ? 1 : 0;
}
