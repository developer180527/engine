// ── fps_shoot_probe — the FPS game's mechanics, played headless (WO-096) ─────
//
// WO-096's last item was "the FPS game plays the same" after its kits moved
// onto the C API. This loads the owner's fps_shooter project (local, not in
// this repository: fps_shooter/ and Kits/ are gitignored) with its four kit
// modules, through engCreateEngine as engine_player does, and plays it through
// a replayed mouse and keyboard, the path a window's clicks and keys take:
//   - a click fires once, the FPS kit's ray hits a crate placed ahead, and the
//     C combat kit takes 34 off its combat.Health; a muzzle-flash light lives
//     and expires; holding fires once (semi-auto); four hits kill (combat.Died);
//   - F picks up a "Pickup*" entity, carried 1.3 m ahead; F again drops it;
//   - 200 counts of mouse motion right turn the view 0.5 rad to the right, and
//     mouse up looks up;
//   - W walks the player forward at 6 m/s, grounded; D strafes right, A left;
//     after a turn, W walks where the view faces;
//   - after turning and looking up, a shot hits what the view points at;
//   - the scene's viewmodel (the camera's child) has a mesh to draw;
//   - with the crate moved aside, a click misses it.
// "Where the view faces" is read as the renderer reads it (the camera's world
// matrix, forward = -row 2: runtime/camera_util.h), not from the kit's own
// vectors, so a kit whose basis disagrees with the picture fails here.
// Registered only where fps_shooter/project.json exists (label "local"); the
// kit modules must be built (each kit's build/ directory). What it cannot see
// is what a screen shows: the impact marker (a headless host has no meshes),
// the tracer, the viewmodel's bob, and hot reload.
#include <eng/engine.h>
#include <eng/eng_world.h>
#include <eng/eng_components.h>

#include "capi/eng_internal.h"
#include "components/camera.h"
#include "components/transform_hierarchy.h"
#include "core/logger.h"
#include "core/transform.h"
#include "runtime/input/input_manager.h"
#include "runtime/input/input_sources.h"
#include "runtime/runtime.h"

#include <flecs.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>

static int g_fail = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("  FAIL  " __VA_ARGS__); std::printf("  (%s)\n", engGetLastErrorMessage()); ++g_fail; } \
                           else { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); } } while (0)

struct Health { float current, max; };   // combat.h's CombatHealth

static EngEngine* g_eng = nullptr;
static input::ReplaySource* g_src = nullptr;
static uint64_t g_t = 1000000ull;

static void steps(int n) {
    for (int i = 0; i < n; ++i) { engStepWithDelta(g_eng, 1.0 / 60.0, nullptr); g_t += 16666667ull; }
}
static void click() {
    g_src->addEvent({g_t, 7, hid::EventType::Button, 0, 0, 1, 0});   // left down
    steps(3);
    g_src->addEvent({g_t, 7, hid::EventType::Button, 0, 0, 0, 0});   // and up
    steps(3);
}
static bool eye(flecs::world& fw, bx::Vec3& pos, bx::Vec3& fwd) {
    bool found = false;
    fw.each([&](flecs::entity e, const Camera& c, const Transform&) {
        if (found || !c.isPrimary) return;
        found = true;
        // Exactly as the renderer builds the game view (runtime/camera_util.h):
        // the world matrix, forward = -row 2.
        float wm[16];
        getWorldMatrix(e, wm);
        pos = {wm[12], wm[13], wm[14]};
        fwd = bx::normalize(bx::Vec3{-wm[8], -wm[9], -wm[10]});
    });
    return found;
}
static size_t logged(uint64_t from, const char* needle) {
    size_t n = 0; elog::Entry e{};
    for (uint64_t q = from; q < elog::written(); ++q)
        if (elog::read(q, e) && std::strstr(e.msg, needle)) ++n;
    return n;
}

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const char* project = argc > 1 ? argv[1] : "fps_shooter";
    EngEngineDesc d = ENG_INIT(EngEngineDesc);
    d.api_version = ENG_API_VERSION;
    d.app_name = "fps_shoot_probe";
    d.project_path = project;
    if (engCreateEngine(&d, &g_eng) != ENG_OK) { std::printf("create: %s\n", engGetLastErrorMessage()); return 1; }

    EngineRuntime* rt = engInternalRuntime(g_eng);
    auto src = std::make_unique<input::ReplaySource>();
    src->addDevice({7, hid::DeviceClass::Mouse, 0, 0, 7, "probe mouse"});
    src->addDevice({8, hid::DeviceClass::Keyboard, 0, 0, 8, "probe keyboard"});
    g_src = src.get();
    rt->inputManager().initWithSource(std::move(src));
    std::ifstream f(std::string(project) + "/input.json");
    std::stringstream ss; ss << f.rdbuf();
    CHECK(rt->inputManager().loadConfigText(ss.str()), "the project's input.json loads (Fire on mouse:left)");

    steps(90);   // the kits start, the player settles on the ground
    EngWorld* w = nullptr;
    CHECK(engCreateWorld(g_eng, nullptr, &w) == ENG_OK && w, "the program gets the project's simulating world");
    if (!w) return 1;
    flecs::world& fw = *engInternalWorldFlecs(w);
    CHECK(engIsCursorCaptured(w) == ENG_TRUE, "the FPS kit captured the cursor at start");

    const EngComponent tf = engFindComponent(w, "core.Transform");
    const EngComponent rb = engFindComponent(w, "core.RigidBody");
    const EngComponent hp = engFindComponent(w, "combat.Health");
    const EngComponent light = engFindComponent(w, "core.Light");
    CHECK(tf && rb && hp, "core.Transform, core.RigidBody and the C kit's combat.Health are registered");

    bx::Vec3 p{0, 0, 0}, fw3{0, 0, 0};
    CHECK(eye(fw, p, fw3), "the primary camera (the player's eye) at (%.2f, %.2f, %.2f) looking (%.2f, %.2f, %.2f)",
          p.x, p.y, p.z, fw3.x, fw3.y, fw3.z);

    // A static 1 m crate 5 m ahead of the eye, with Health.
    EngEntity target = 0;
    engCreateEntity(w, "ProbeTarget", &target);
    EngTransform t = {{p.x + fw3.x * 5, p.y + fw3.y * 5, p.z + fw3.z * 5}, {0, 0, 0, 1}, {1, 1, 1}};
    engAddComponent(w, target, tf, &t, sizeof t);
    EngRigidBody body{};
    body.body_type = ENG_BODY_STATIC; body.shape = ENG_SHAPE_BOX; body.mass = 0; body.restitution = 0.3f;
    body.friction = 0.6f; body.use_gravity = 0; body.half_extent = {0.5f, 0.5f, 0.5f}; body.radius = 0.5f; body.half_height = 0.5f;
    CHECK(engAddComponent(w, target, rb, &body, sizeof body) == ENG_OK, "the crate gets a static box body");
    const Health full{100, 100};
    CHECK(engAddComponent(w, target, hp, &full, sizeof full) == ENG_OK, "and combat.Health 100/100");
    steps(10);   // the body enters the physics world

    auto health = [&]() { Health h{}; engGetComponent(w, target, hp, &h, sizeof h); return h.current; };
    auto lights = [&]() { size_t n = 0; fw.each([&](flecs::entity e, const Transform&) {
        if (light && engHasComponent(w, (EngEntity)e.id(), light)) ++n; }); return n; };


    std::printf("-- the viewmodel: the camera's child in the scene has a mesh --\n");
    {
        std::ifstream sf(std::string(project) + "/assets/scenes/main.scene");
        std::stringstream sc; sc << sf.rdbuf();
        const std::string scene = sc.str();
        // Light reading, enough for the authored file: the entity naming the
        // camera as parent, and whether its object has a meshRenderer.
        const size_t at = scene.find("\"parentId\": 1");
        CHECK(at != std::string::npos, "an entity is parented to the player camera (id 1)");
        if (at != std::string::npos) {
            const size_t open = scene.rfind("\n    {", at), close = scene.find("\n    }", at);
            const std::string obj = scene.substr(open, close - open);
            CHECK(obj.find("\"meshRenderer\"") != std::string::npos,
                  "and it has a meshRenderer, so the kit has a gun to draw and bob");
        }
    }
    std::printf("-- a click with the crate ahead --\n");
    const uint64_t at = elog::written();
    const size_t lightsBefore = lights();
    g_src->addEvent({g_t, 7, hid::EventType::Button, 0, 0, 1, 0});
    steps(1);
    const size_t lightsDuring = lights();
    steps(2);
    g_src->addEvent({g_t, 7, hid::EventType::Button, 0, 0, 0, 0});
    steps(3);
    CHECK(logged(at, "shot -> hit") == 1, "the FPS kit fired once and its ray hit (%zu hit line(s), %zu miss)",
          logged(at, "shot -> hit"), logged(at, "shot -> miss"));
    char want[64]; std::snprintf(want, sizeof want, "shot -> hit %llu ", (unsigned long long)target);
    CHECK(logged(at, want) == 1, "and what it hit is the crate (%llu)", (unsigned long long)target);
    CHECK(std::fabs(health() - 66.0f) < 0.01f, "the C combat kit took 34 off its Health: %.1f", health());
    CHECK(lightsDuring == lightsBefore + 1, "a muzzle-flash light while the shot is fresh (%zu -> %zu)", lightsBefore, lightsDuring);
    steps(30);
    CHECK(lights() == lightsBefore, "and gone after its life (%zu)", lights());

    std::printf("-- holding the button fires once (semi-auto) --\n");
    const uint64_t at2 = elog::written();
    g_src->addEvent({g_t, 7, hid::EventType::Button, 0, 0, 1, 0});
    steps(60);
    g_src->addEvent({g_t, 7, hid::EventType::Button, 0, 0, 0, 0});
    steps(3);
    CHECK(logged(at2, "shot -> ") == 1, "one shot in a second of holding (%zu)", logged(at2, "shot -> "));
    CHECK(std::fabs(health() - 32.0f) < 0.01f, "Health 32 after the second hit: %.1f", health());

    std::printf("-- three more clicks: dead at 0 --\n");
    click(); click();
    CHECK(health() <= 0.0f, "Health %.1f after the fourth hit", health());
    const EngComponent died = engFindComponent(w, "combat.Died");
    CHECK(died && engHasComponent(w, target, died), "the combat kit marked it combat.Died");


    std::printf("-- pickup: F grabs a Pickup* ahead, F again drops it --\n");
    {
        eye(fw, p, fw3);
        EngEntity item = 0;
        engCreateEntity(w, "PickupProbe", &item);
        EngTransform it = {{p.x + fw3.x * 2, p.y + fw3.y * 2, p.z + fw3.z * 2}, {0, 0, 0, 1}, {0.3f, 0.3f, 0.3f}};
        engAddComponent(w, item, tf, &it, sizeof it);
        steps(2);
        auto key = [&](uint16_t usage) {
            g_src->addEvent({g_t, 8, hid::EventType::Key, 0, usage, 1, 0}); steps(2);
            g_src->addEvent({g_t, 8, hid::EventType::Key, 0, usage, 0, 0}); steps(2);
        };
        auto pos = [&]() { EngTransform x{}; engGetComponent(w, item, tf, &x, sizeof x); return x.position; };
        key(0x09);   // F
        EngVec3 held = pos();
        const float dHeld = std::sqrt((held.x - p.x) * (held.x - p.x) + (held.y - p.y) * (held.y - p.y) + (held.z - p.z) * (held.z - p.z));
        CHECK(std::fabs(dHeld - 1.3f) < 0.05f, "held 1.3 m in front of the eye (%.2f m)", dHeld);
        key(0x09);
        EngVec3 dropped = pos();
        const float dDrop = std::sqrt((dropped.x - p.x) * (dropped.x - p.x) + (dropped.y - p.y) * (dropped.y - p.y) + (dropped.z - p.z) * (dropped.z - p.z));
        CHECK(std::fabs(dDrop - 1.6f) < 0.05f, "dropped 1.6 m ahead (%.2f m)", dDrop);
        steps(4);
        EngVec3 still = pos();
        CHECK(still.x == dropped.x && still.z == dropped.z, "and no longer carried");
        engDestroyEntity(w, item);
    }

    std::printf("-- mouse look: right turns right --\n");
    {
        bx::Vec3 p0{0, 0, 0}, f0{0, 0, 0}, p1{0, 0, 0}, f1{0, 0, 0};
        eye(fw, p0, f0);
        g_src->addEvent({g_t, 7, hid::EventType::MouseMotion, 0, 0, 200, 0});   // 200 counts right
        steps(2);
        eye(fw, p1, f1);
        // Right of a -Z view is +X: turning right moves forward toward +X.
        const float turn = std::atan2(f0.x * f1.z - f0.z * f1.x, f0.x * f1.x + f0.z * f1.z);
        std::printf("        forward (%.3f, %.3f) -> (%.3f, %.3f), signed turn %.3f rad\n", f0.x, f0.z, f1.x, f1.z, turn);
        CHECK(std::fabs(std::fabs(turn) - 0.5f) < 0.02f, "200 counts turn the view 0.5 rad (sensitivity 0.0025)");
        const float rightward = (f1.x - f0.x) * (-f0.z) + (f1.z - f0.z) * (f0.x);   // dot with the old right vector (-fz, fx)
        CHECK(rightward > 0.0f, "toward the old right-hand side (%.3f)", rightward);
        g_src->addEvent({g_t, 7, hid::EventType::MouseMotion, 0, 0, -200, 0});   // and back
        steps(2);
    }

    std::printf("-- walking: W moves the player forward --\n");
    {
        bx::Vec3 p0{0, 0, 0}, f0{0, 0, 0}, p1{0, 0, 0}, f1{0, 0, 0};
        eye(fw, p0, f0);
        g_src->addEvent({g_t, 8, hid::EventType::Key, 0, 0x1A, 1, 0});   // W down
        steps(30);
        g_src->addEvent({g_t, 8, hid::EventType::Key, 0, 0x1A, 0, 0});
        steps(10);
        eye(fw, p1, f1);
        const float along = (p1.x - p0.x) * f0.x + (p1.z - p0.z) * f0.z;
        CHECK(along > 2.0f, "half a second of W carries the eye %.2f m forward (6 m/s)", along);
        CHECK(std::fabs(p1.y - p0.y) < 0.05f, "on the ground still (eye %.2f -> %.2f)", p0.y, p1.y);
    }

    std::printf("-- strafing: D moves toward the view's right, A toward its left --\n");
    {
        auto strafe = [&](uint16_t usage) {
            bx::Vec3 p0{0, 0, 0}, f0{0, 0, 0}, p1{0, 0, 0}, f1{0, 0, 0};
            eye(fw, p0, f0);
            g_src->addEvent({g_t, 8, hid::EventType::Key, 0, usage, 1, 0});
            steps(30);
            g_src->addEvent({g_t, 8, hid::EventType::Key, 0, usage, 0, 0});
            steps(10);
            eye(fw, p1, f1);
            return (p1.x - p0.x) * (-f0.z) + (p1.z - p0.z) * f0.x;   // along the view's right (-fz, fx)
        };
        const float d = strafe(0x07), a = strafe(0x04);   // D, A
        CHECK(d > 2.0f, "D: %.2f m along the view's right", d);
        CHECK(a < -2.0f, "A: %.2f m along it (to the left)", a);
    }

    std::printf("-- after a turn, W walks where the view faces --\n");
    {
        g_src->addEvent({g_t, 7, hid::EventType::MouseMotion, 0, 0, 200, 0});   // 0.5 rad right
        steps(2);
        bx::Vec3 p0{0, 0, 0}, f0{0, 0, 0}, p1{0, 0, 0}, f1{0, 0, 0};
        eye(fw, p0, f0);
        g_src->addEvent({g_t, 8, hid::EventType::Key, 0, 0x1A, 1, 0});
        steps(30);
        g_src->addEvent({g_t, 8, hid::EventType::Key, 0, 0x1A, 0, 0});
        steps(10);
        eye(fw, p1, f1);
        const float along = (p1.x - p0.x) * f0.x + (p1.z - p0.z) * f0.z;
        const float across = (p1.x - p0.x) * (-f0.z) + (p1.z - p0.z) * f0.x;
        CHECK(along > 2.0f && std::fabs(across) < 0.1f, "forward %.2f m, sideways %.2f m", along, across);
        g_src->addEvent({g_t, 7, hid::EventType::MouseMotion, 0, 0, -200, 0});
        steps(2);
    }

    std::printf("-- mouse up looks up --\n");
    {
        bx::Vec3 p0{0, 0, 0}, f0{0, 0, 0}, p1{0, 0, 0}, f1{0, 0, 0};
        eye(fw, p0, f0);
        g_src->addEvent({g_t, 7, hid::EventType::MouseMotion, 0, 0, 0, -200});   // up: y counts fall
        steps(2);
        eye(fw, p1, f1);
        CHECK(f1.y > 0.4f, "the view tilts up (forward y %.3f -> %.3f)", f0.y, f1.y);
        g_src->addEvent({g_t, 7, hid::EventType::MouseMotion, 0, 0, 0, 200});
        steps(2);
    }

    std::printf("-- after turning and looking up, a shot goes where the view points --\n");
    {
        g_src->addEvent({g_t, 7, hid::EventType::MouseMotion, 0, 0, 200, -80});   // right and a little up
        steps(2);
        bx::Vec3 pe{0, 0, 0}, fe{0, 0, 0};
        eye(fw, pe, fe);
        EngEntity aimed = 0;
        engCreateEntity(w, "ProbeAimed", &aimed);
        EngTransform ta = {{pe.x + fe.x * 6, pe.y + fe.y * 6, pe.z + fe.z * 6}, {0, 0, 0, 1}, {1, 1, 1}};
        engAddComponent(w, aimed, tf, &ta, sizeof ta);
        EngRigidBody b2{};
        b2.body_type = ENG_BODY_STATIC; b2.shape = ENG_SHAPE_BOX; b2.restitution = 0.3f; b2.friction = 0.6f;
        b2.half_extent = {0.3f, 0.3f, 0.3f}; b2.radius = 0.5f; b2.half_height = 0.5f;
        engAddComponent(w, aimed, rb, &b2, sizeof b2);
        engAddComponent(w, aimed, hp, &full, sizeof full);
        steps(10);
        const uint64_t atA = elog::written();
        click();
        char wantA[64]; std::snprintf(wantA, sizeof wantA, "shot -> hit %llu ", (unsigned long long)aimed);
        CHECK(logged(atA, wantA) == 1, "the 0.6 m crate 6 m along the view is hit");
        engDestroyEntity(w, aimed);
        g_src->addEvent({g_t, 7, hid::EventType::MouseMotion, 0, 0, -200, 80});
        steps(2);
    }

    std::printf("-- the crate moved aside: a miss --\n");
    eye(fw, p, fw3);
    EngEntity other = 0;
    engCreateEntity(w, "ProbeAside", &other);
    EngTransform t2 = {{p.x + fw3.z * 5, p.y, p.z - fw3.x * 5}, {0, 0, 0, 1}, {1, 1, 1}};   // 5 m to the side
    engAddComponent(w, other, tf, &t2, sizeof t2);
    engAddComponent(w, other, rb, &body, sizeof body);
    engAddComponent(w, other, hp, &full, sizeof full);
    engDestroyEntity(w, target);
    steps(10);
    const uint64_t at3 = elog::written();
    click();
    Health ho{}; engGetComponent(w, other, hp, &ho, sizeof ho);
    CHECK(logged(at3, "shot -> ") == 1 && logged(at3, want) == 0, "one shot, not at the old crate");
    CHECK(ho.current == 100.0f, "the crate to the side is untouched: %.1f", ho.current);

    engDestroyWorld(w);
    engDestroyEngine(g_eng);
    std::printf(g_fail ? "\nfps_shoot_probe: %d FAILURE(S)\n" : "\nfps_shoot_probe: ALL PASS\n", g_fail);
    return g_fail ? 1 : 0;
}
