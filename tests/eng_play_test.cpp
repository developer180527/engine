// ── eng_play_test — the calls a kit makes beyond the world (WO-096 part 2) ───
//
// A floor (set up through engine internals, since a rigid body is not a C
// component yet) and a character made through the C API, stepped with
// engStepWithDelta. Everything else is the C API, called from a C system each
// fixed step, as a kit calls it:
//   - a batched raycast hits the floor, misses past it, and misses for a ray of
//     zero direction or length;
//   - contacts (WO-052): a ball made through the C API lands on the floor; a
//     FIXED_UPDATE system sees its begin one step late, and every step's
//     records exactly once; engGetEntityContacts is engGetContacts' slice;
//     bad arguments are refused, and a core.CollisionEvents a kit scribbles
//     on gives fewer records, never a pointer outside the stream (fuzzed);
//   - a character walks, two contributions in one step add up, and it jumps
//     when grounded (core.CharacterState);
//   - an entity with no CharacterController is refused, a stale one too;
//   - a sensor made through the C API (core.RigidBody's sensor, WO-126): the
//     character walks through it, and both see it enter once and leave once;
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
#include <chrono>
#include <eng/engine.h>

#include "capi/eng_internal.h"
#include "components/collision_events.h"
#include "components/entity_id_util.h"
#include "components/mesh_renderer.h"
#include "components/rigid_body.h"
#include "core/debug_draw.h"
#include "core/logger.h"
#include "core/transform.h"
#include "render/primitive_library.h"
#include "runtime/scripting/script_services.h"
#include "components/skinned_mesh.h"
#include "runtime/services/anim_service.h"
#include "runtime/services/nav_service.h"
#include "scene/unresolved_mesh.h"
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

// What a contact-reading kit sees, each fixed step (WO-052).
struct ContactWatch {
    EngEntity ball = 0, floor = 0;
    EngComponent events = 0;
    uint64_t lastTick = 0;       // the stream tick last seen
    int steps = 0, began = 0, ended = 0, seenTwice = 0, notLate = 0, disagree = 0, badRecord = 0;
    float firstSpeed = 0.0f;     // the landing's: settling contacts after it are slower
};

static void watchContacts(const EngSystemContext* c, const EngQueryBatch*) {
    ContactWatch* cw = static_cast<ContactWatch*>(c->user);
    if (!cw->ball) return;
    ++cw->steps;
    const EngContact* all = nullptr;
    uint32_t n = 0;
    const EngContact* mine = nullptr;
    uint32_t m = 0;
    if (engGetContacts(c->world, &all, &n) != ENG_OK || engGetEntityContacts(c->world, cw->ball, &mine, &m) != ENG_OK) {
        ++cw->disagree;
        return;
    }
    // The slice is exactly the stream's records whose self is the ball.
    uint32_t expect = 0;
    for (uint32_t i = 0; i < n; ++i) expect += all[i].self == cw->ball;
    if (m != expect || (m && (mine < all || mine + m > all + n))) ++cw->disagree;
    if (!m) return;
    EngCollisionEvents ev{};
    engGetComponent(c->world, cw->ball, cw->events, &ev, sizeof ev);
    // Before physics: the previous step's records, each step's once.
    if (ev.tick + 1 != c->tick) ++cw->notLate;
    if (ev.tick == cw->lastTick) ++cw->seenTwice;
    cw->lastTick = ev.tick;
    for (uint32_t i = 0; i < m; ++i) {
        if (mine[i].self != cw->ball || mine[i].other != cw->floor) ++cw->badRecord;
        if (mine[i].kind == ENG_CONTACT_BEGAN) {
            if (!cw->began++) cw->firstSpeed = mine[i].speed;
            if (!(mine[i].normal.y < -0.9f && mine[i].speed >= 0.0f && std::fabs(mine[i].point.y) < 0.05f)) ++cw->badRecord;
        } else {
            ++cw->ended;
        }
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
    AnimState is = AnimState::Animated;
    AnimState state(flecs::world&, flecs::entity_t) const override { return is; }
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
    // Code-first has no input.json: the default actions, or nothing could move
    // (WO-124, BUG-0248).
    CHECK(rt->inputManager().hasAction("Move") && rt->inputManager().hasAction("Jump") &&
              rt->inputManager().hasAction("Fire"),
          "a code-first program has the default actions");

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
    engAddComponent(world, hero, transform, &t, sizeof t);
    EngCharacterController cc{};
    engAddComponent(world, hero, controller, nullptr, 0);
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
    EngCharacterState st{};
    const EngComponent state = engFindComponent(world, "core.CharacterState");
    CHECK(engGetComponent(world, hero, state, &st, sizeof st) == ENG_OK && st.grounded == 1, "the character stands on the floor (core.CharacterState)");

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
    {
        // A character's capsule stops a ray, and the hit names it: a shooter's
        // hitscan (WO-124, BUG-0249). The hero stands about x 0, 0.3 wide.
        EngTransform ht{};
        engGetComponent(world, hero, transform, &ht, sizeof ht);
        const EngRay atHero = {{ht.position.x + 5.0f, ht.position.y, ht.position.z}, {-1, 0, 0}, 20.0f};
        EngRayHit hh{};
        CHECK(engRaycast(world, &atHero, 1, &hh) == ENG_OK && hh.hit && hh.entity == hero &&
                  std::fabs(hh.distance - 4.7f) < 0.05f && hh.normal.x > 0.9f,
              "a ray at the character stops at its capsule (entity %llu, %g away)",
              (unsigned long long)hh.entity, hh.distance);
    }
    {
        // A rotated body is drawn where it collides (BUG-0255). A bar 8 long,
        // turned +45 degrees about Y, lies along (1, 0, -1): physics and the
        // world matrix the renderer draws with must agree. The renderer turned
        // it the other way, along (1, 0, 1).
        RigidBody rb{};
        rb.bodyType = PhysicsBodyType::Static;
        rb.halfExtent = {4.0f, 0.5f, 0.3f};
        const float s45 = 0.38268343f, c45 = 0.92387953f;   // sin and cos of 22.5 degrees
        flecs::entity bar = w.entity("turned_bar").set<Transform>({{20, 1, 20}, {0, s45, 0, c45}, {1, 1, 1}}).set<RigidBody>(rb);
        steps(engine, 2);
        const EngRay down[2] = {{{22, 5, 18}, {0, -1, 0}, 20.0f}, {{22, 5, 22}, {0, -1, 0}, 20.0f}};
        EngRayHit dh[2]{};
        CHECK(engRaycast(world, down, 2, dh) == ENG_OK && dh[0].hit && dh[0].entity == bar.id() &&
                  !(dh[1].hit && dh[1].entity == bar.id()),
              "physics: the bar is under (22, 18), not under (22, 22)");
        float wm[16];
        getWorldMatrix(bar, wm);
        CHECK(std::fabs(wm[0] - 0.70710678f) < 1e-4f && std::fabs(wm[1]) < 1e-4f && std::fabs(wm[2] + 0.70710678f) < 1e-4f,
              "drawn: its long axis is (0.707, 0, -0.707), where physics has it (%g %g %g)", wm[0], wm[1], wm[2]);
        bar.destruct();
    }
    CHECK(engRaycast(world, rays, 0, nullptr) == ENG_OK, "no rays: fine");
    CHECK(engRaycast(world, nullptr, 1, hits) == ENG_ERROR_INVALID_ARGUMENT, "rays NULL with a count: refused");

    std::printf("-- contacts --\n");
    {
        ContactWatch cw;
        cw.floor = floor.id();
        cw.events = engFindComponent(world, "core.CollisionEvents");
        CHECK(cw.events != 0, "core.CollisionEvents is found by name");
        EngSystemDesc wd = ENG_INIT(EngSystemDesc);
        wd.phase = ENG_PHASE_FIXED_UPDATE;
        wd.name = "test.contacts";
        wd.fn = watchContacts;
        wd.user = &cw;
        EngSystem watch = 0;
        CHECK(engCreateSystem(world, &wd, &watch) == ENG_OK, "a fixed-step system that reads contacts");
        // A ball 2 m up, away from the character and the rays.
        EngEntity ball = 0;
        engCreateEntity(world, "Ball", &ball);
        EngTransform bt = {{-10, 2.0f, -10}, {0, 0, 0, 1}, {1, 1, 1}};
        engAddComponent(world, ball, transform, &bt, sizeof bt);
        const EngComponent rigid = engFindComponent(world, "core.RigidBody");
        EngRigidBody rbd{};
        engAddComponent(world, ball, rigid, nullptr, 0);
        engGetComponent(world, ball, rigid, &rbd, sizeof rbd);
        rbd.shape = ENG_SHAPE_SPHERE;
        rbd.radius = 0.5f;
        rbd.restitution = 0.0f;
        engSetComponent(world, ball, rigid, &rbd, sizeof rbd);
        ensureEntityId(flecs::entity(w, ball));
        cw.ball = ball;
        steps(engine, 90);   // it falls for about half a second, lands, and rests
        // Falling 1.5 m: about 5.4 m/s at the floor.
        CHECK(cw.began >= 1 && cw.badRecord == 0 && cw.firstSpeed > 4.5f && cw.firstSpeed < 6.5f,
              "the ball's begins with the floor: a normal towards it, the point at its top, and the landing's speed "
              "is the fall's (%.2f m/s; %d begins, %d wrong)", cw.firstSpeed, cw.began, cw.badRecord);
        CHECK(cw.disagree == 0, "engGetEntityContacts is exactly engGetContacts' records for the ball, every step (%d not)",
              cw.disagree);
        CHECK(cw.notLate == 0 && cw.seenTwice == 0, "FIXED_UPDATE sees the step before's records, each step's once "
              "(%d not late by one, %d seen twice)", cw.notLate, cw.seenTwice);
        EngCollisionEvents ev{};
        CHECK(engGetComponent(world, ball, cw.events, &ev, sizeof ev) == ENG_OK && ev.entered == 0 && ev.exited == 0,
              "resting, nothing begins or ends: zero counts");

        std::printf("-- contacts: refusals and a scribbled view --\n");
        const EngContact* out = nullptr;
        uint32_t count = 7;
        CHECK(engGetContacts(nullptr, &out, &count) == ENG_ERROR_INVALID_ARGUMENT && count == 0, "no world: refused, count 0");
        CHECK(engGetContacts(world, nullptr, &count) == ENG_ERROR_INVALID_ARGUMENT, "no out: refused");
        CHECK(engGetEntityContacts(world, 0, &out, &count) == ENG_ERROR_INVALID_ARGUMENT, "entity 0: refused");
        EngEntity gone = 0;
        engCreateEntity(world, "Gone", &gone);
        engDestroyEntity(world, gone);
        CHECK(engGetEntityContacts(world, gone, &out, &count) == ENG_ERROR_STALE_HANDLE, "a destroyed entity: stale");
        CHECK(engGetEntityContacts(world, hero, &out, &count) == ENG_OK && count == 0 && out == nullptr,
              "an entity that never touched a body: zero records");

        // A second ball lands: a step with records for it. Then scribble on
        // its view. (A dynamic body's pose is physics', so the first cannot
        // simply be lifted.)
        cw.ball = 0;   // the system stops reading
        engCreateEntity(world, "Ball2", &ball);
        EngTransform bt2 = {{-14, 1.0f, -14}, {0, 0, 0, 1}, {1, 1, 1}};
        engAddComponent(world, ball, transform, &bt2, sizeof bt2);
        engAddComponent(world, ball, rigid, &rbd, sizeof rbd);
        ensureEntityId(flecs::entity(w, ball));
        int landed = 0;
        for (int i = 0; i < 60 && !landed; ++i) {
            steps(engine, 1);
            engGetComponent(world, ball, cw.events, &ev, sizeof ev);
            landed = ev.entered != 0;
        }
        const EngContact* all = nullptr;
        uint32_t n = 0;
        engGetContacts(world, &all, &n);
        CHECK(landed && n > 0, "dropped again: a step with records (%u in the stream)", n);
        const EngCollisionEvents real = ev;
        const flecs::entity_t cwEventsId = engInternalWorldFlecs(world)->id<CollisionEvents>();
        uint64_t rng = 0x9e3779b97f4a7c15ull;
        auto next = [&] { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return rng; };
        int escaped = 0, wrongSelf = 0, kept = 0;
        for (int i = 0; i < 20000; ++i) {
            EngCollisionEvents bad = real;
            switch (next() % 4) {
            case 0: bad.first = (uint32_t)next(); break;
            case 1: bad.entered = (uint32_t)next(); bad.exited = (uint32_t)next(); break;
            case 2: bad.first = (uint32_t)(next() % (n + 2)); bad.entered = (uint32_t)(next() % (n + 2)); break;
            default: std::memcpy(&bad, &rng, sizeof rng); bad.first = (uint32_t)next(); bad.exited = (uint32_t)next(); break;
            }
            if (next() % 2) bad.tick = real.tick;
            // Through the engine's C++, as a C++ kit could: the C API refuses
            // to write core.CollisionEvents (WO-113), so it is scribbled here.
            ecs_set_id(engInternalWorldFlecs(world)->c_ptr(), ball, cwEventsId, sizeof bad, &bad);
            if (engGetEntityContacts(world, ball, &out, &count) != ENG_OK) { ++escaped; continue; }
            if (!count) continue;
            ++kept;
            if (out < all || out + count > all + n) ++escaped;
            for (uint32_t k = 0; k < count && out >= all && out + count <= all + n; ++k) wrongSelf += out[k].self != ball;
        }
        ecs_set_id(engInternalWorldFlecs(world)->c_ptr(), ball, cwEventsId, sizeof real, &real);
        CHECK(escaped == 0 && wrongSelf == 0, "20 000 scribbled views: never a record outside the stream or another "
              "entity's (%d outside, %d another's; %d gave records)", escaped, wrongSelf, kept);
        CHECK(engGetEntityContacts(world, ball, &out, &count) == ENG_OK && count == real.entered + real.exited,
              "the real view back: its records again (%u)", count);
        engDestroySystem(world, watch);
    }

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

    std::printf("-- a sensor --\n");
    {
        steps(engine, 60);   // down from the jump above
        EngTransform ht{};
        engGetComponent(world, hero, transform, &ht, sizeof ht);
        const EngComponent rigid = engFindComponent(world, "core.RigidBody");
        EngEntity trigger = 0;
        engCreateEntity(world, "Trigger", &trigger);
        EngTransform tt = {{ht.position.x + 3.0f, 1.0f, ht.position.z}, {0, 0, 0, 1}, {1, 1, 1}};
        engAddComponent(world, trigger, transform, &tt, sizeof tt);
        EngRigidBody tb{};
        engAddComponent(world, trigger, rigid, nullptr, 0);
        engGetComponent(world, trigger, rigid, &tb, sizeof tb);
        CHECK(tb.sensor == 0, "a new body is not a sensor");
        tb.body_type = ENG_BODY_STATIC;
        tb.fit_to_mesh = 0;
        tb.half_extent = {1.0f, 1.0f, 1.0f};
        tb.sensor = 7;
        CHECK(engSetComponent(world, trigger, rigid, &tb, sizeof tb) == ENG_OK &&
                  engGetComponent(world, trigger, rigid, &tb, sizeof tb) == ENG_OK && tb.sensor == 1,
              "sensor set through the C API, any nonzero read as 1");
        ensureEntityId(flecs::entity(w, trigger));
        steps(engine, 2);
        int in = 0, out = 0, mirrored = 0, wrong = 0;
        float highest = -1e9f;
        s.who = hero;
        s.calls = 1;
        s.vx = 3.0f;
        for (int i = 0; i < 150; ++i) {   // 2.5 s at 3 m/s: in at about 1.7 m, out at about 4.3 m
            if (i == 120) s.vx = 0.0f;
            steps(engine, 1);
            EngTransform at{};
            engGetComponent(world, hero, transform, &at, sizeof at);
            highest = std::max(highest, at.position.y);
            const EngContact* tc = nullptr;
            uint32_t tn = 0;
            engGetEntityContacts(world, trigger, &tc, &tn);
            for (uint32_t k = 0; k < tn; ++k) {
                if (tc[k].other != hero) { ++wrong; continue; }
                (tc[k].kind == ENG_CONTACT_BEGAN ? in : out) += 1;
            }
            const EngContact* hc = nullptr;
            uint32_t hn = 0;
            engGetEntityContacts(world, hero, &hc, &hn);
            for (uint32_t k = 0; k < hn; ++k) mirrored += hc[k].other == trigger;
        }
        s.calls = 0;
        EngTransform past{};
        engGetComponent(world, hero, transform, &past, sizeof past);
        CHECK(past.position.x > tt.position.x + 1.3f, "the character walked through it (x %.2f y %.2f, its far side %.2f)",
              past.position.x, past.position.y, tt.position.x + 1.0f);
        CHECK(in == 1 && out == 1 && wrong == 0, "the sensor saw it enter once and leave once (%d in, %d out, %d other)",
              in, out, wrong);
        CHECK(mirrored == 2, "and the character saw the same from its side (%d records)", mirrored);
        engDestroyEntity(world, trigger);
        steps(engine, 2);
    }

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
        host->setNavService(&rt->navMesh());   // the engine's own again
    }

    std::printf("-- built-in meshes --\n");
    {
        // Headless too (WO-124): with no GPU device a primitive is a registry
        // entry with bounds and no buffers, which is all a handle needs.
        uint32_t mesh = 7;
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
        CHECK(engAddComponent(world, spark, mr, &r, sizeof r) == ENG_OK &&
                  flecs::entity(w, spark).get<MeshRenderer>().mesh == rt->primitives().sphere(),
              "on a MeshRenderer, it is the engine's sphere");
        CHECK(engGetPrimitiveMesh(world, 3, &mesh) == ENG_ERROR_INVALID_ARGUMENT, "a primitive that is not one: refused");
    }

    std::printf("-- a material made in code --\n");
    {
        // No project, no file, headless (WO-124): a colour for a primitive.
        MaterialRegistry& mats = rt->ctx().materials;
        const size_t before = mats.materialCount();
        EngMaterialDesc md{sizeof md, {0.4f, 0.55f, 0.3f}, 0.9f, 0.1f};
        uint32_t sick = 0, again = 0;
        CHECK(engCreateMaterial(world, &md, &sick) == ENG_OK && sick != 0, "a material from a colour (%u)", sick);
        const Material* m = mats.getMaterial(MaterialHandle{sick});
        const float* c = m ? m->block(Material::kStdColorBlock, 4) : nullptr;
        const float* p = m ? m->block(Material::kStdParamsBlock, 4) : nullptr;
        CHECK(c && c[0] == 0.4f && c[1] == 0.55f && c[2] == 0.3f && c[3] == 1.0f &&
                  p && p[Material::kStdRoughness] == 0.9f && p[Material::kStdMetallic] == 0.1f,
              "on the standard shader, with the colour, roughness and metallic given");
        CHECK(engCreateMaterial(world, &md, &again) == ENG_OK && again != sick && mats.materialCount() == before + 2,
              "each call makes another");
        CHECK(rt->assetService().materialNameOf(MaterialHandle{sick}).empty(), "with no authored name");

        EngEntity zed = 0;
        engCreateEntity(world, "zed", &zed);
        uint32_t cube = 0;
        engGetPrimitiveMesh(world, ENG_PRIMITIVE_CUBE, &cube);
        const EngMeshRenderer r{cube, sick};
        CHECK(engAddComponent(world, zed, engFindComponent(world, "core.MeshRenderer"), &r, sizeof r) == ENG_OK &&
                  flecs::entity(w, zed).get<MeshRenderer>().materialOverride.id == sick,
              "a primitive's material_override");

        uint32_t bad = 5;
        EngMaterialDesc no = md;
        no.base_color.y = -0.1f;
        CHECK(engCreateMaterial(world, &no, &bad) == ENG_ERROR_INVALID_ARGUMENT && bad == 0, "a negative colour: refused, out 0");
        no = md; no.base_color.x = std::nanf("");
        CHECK(engCreateMaterial(world, &no, &bad) == ENG_ERROR_INVALID_ARGUMENT, "a colour that is not a number: refused");
        no = md; no.roughness = 1.5f;
        CHECK(engCreateMaterial(world, &no, &bad) == ENG_ERROR_INVALID_ARGUMENT, "roughness past 1: refused");
        no = md; no.metallic = std::nanf("");
        CHECK(engCreateMaterial(world, &no, &bad) == ENG_ERROR_INVALID_ARGUMENT, "metallic not a number: refused");
        no = md; no.struct_size = 8;
        CHECK(engCreateMaterial(world, &no, &bad) == ENG_ERROR_INVALID_ARGUMENT, "a desc shorter than the first: refused");
        CHECK(engCreateMaterial(world, nullptr, &bad) == ENG_ERROR_INVALID_ARGUMENT &&
                  engCreateMaterial(world, &md, nullptr) == ENG_ERROR_INVALID_ARGUMENT,
              "no desc, or no out: refused");
        CHECK(mats.materialCount() == before + 2, "and nothing made by a refusal");

        CHECK(engUnloadMaterial(world, again) == ENG_OK && mats.getMaterial(MaterialHandle{again}) == nullptr,
              "released with engUnloadMaterial, no simulation needed");
        CHECK(engUnloadMaterial(world, again) == ENG_ERROR_NOT_FOUND, "released twice: not found");
    }

    std::printf("-- a body fits its mesh --\n");
    {
        // A body sized from its own mesh (WO-124): the cube spans -1..1, so a
        // fitted box has half extent 1 where the default is 0.5; the sizes
        // found are written back, so a host without the mesh agrees.
        uint32_t cube = 0, plane = 0;
        engGetPrimitiveMesh(world, ENG_PRIMITIVE_CUBE, &cube);
        engGetPrimitiveMesh(world, ENG_PRIMITIVE_PLANE, &plane);
        const EngComponent mr = engFindComponent(world, "core.MeshRenderer");
        const EngComponent rbc = engFindComponent(world, "core.RigidBody");
        auto slab = [&](float x, uint32_t m, EngVec3 scale, bool fit) {
            EngEntity e = 0;
            engCreateEntity(world, "slab", &e);
            const EngTransform st = {{x, 0, 30}, {0, 0, 0, 1}, scale};
            engAddComponent(world, e, transform, &st, sizeof st);
            const EngMeshRenderer r{m, 0};
            engAddComponent(world, e, mr, &r, sizeof r);
            EngRigidBody b{};
            if (fit) {
                engAddComponent(world, e, rbc, nullptr, 0);   // a new one: fits
                engGetComponent(world, e, rbc, &b, sizeof b);
            } else {
                b.mass = 1; b.half_extent = {0.5f, 0.5f, 0.5f};   // zero-filled: does not fit
            }
            b.body_type = ENG_BODY_STATIC;
            fit ? engSetComponent(world, e, rbc, &b, sizeof b) : engAddComponent(world, e, rbc, &b, sizeof b);
            return e;
        };
        const EngEntity fitted = slab(30, cube, {2, 0.5f, 2}, true);
        const EngEntity asSet = slab(36, cube, {2, 0.5f, 2}, false);
        const EngEntity flat = slab(42, plane, {4, 1, 4}, true);
        // A capsule fitted to the cube is as tall as it is wide: no cylinder
        // (halfHeight 0), which Jolt makes a sphere rather than refuse.
        const EngEntity round = slab(48, cube, {1, 1, 1}, true);
        {
            EngRigidBody b{};
            engGetComponent(world, round, rbc, &b, sizeof b);
            b.shape = ENG_SHAPE_CAPSULE;
            engSetComponent(world, round, rbc, &b, sizeof b);
        }
        steps(engine, 2);
        auto topAt = [&](float x) {
            const EngRay down = {{x, 5, 30}, {0, -1, 0}, 10};
            EngRayHit h{};
            engRaycast(world, &down, 1, &h);
            return h.hit ? h.point.y : -99.0f;
        };
        EngRigidBody got{};
        engGetComponent(world, fitted, rbc, &got, sizeof got);
        CHECK(got.fit_to_mesh == 1 && got.half_extent.x == 1 && got.half_extent.y == 1 && got.half_extent.z == 1 &&
                  got.center.x == 0 && got.center.y == 0,
              "a new body on the cube is written back with the cube's size (%g %g %g)",
              got.half_extent.x, got.half_extent.y, got.half_extent.z);
        CHECK(std::fabs(topAt(30) - 0.5f) < 1e-3f, "and stops a ray where the cube is drawn, 0.5 up (%g)", topAt(30));
        CHECK(std::fabs(topAt(36) - 0.25f) < 1e-3f, "a zero-filled body keeps the size it was given (%g)", topAt(36));
        CHECK(topAt(42) > -0.01f && topAt(42) < 0.02f, "a plane fits as a thin slab at its surface (%g)", topAt(42));
        CHECK(std::fabs(topAt(48) - 1.0f) < 1e-3f, "a capsule fitted to the cube is made, and stops a ray at its top (%g)",
              topAt(48));
        (void)asSet; (void)flat;

        // The fit itself, for a mesh whose pivot is not its middle.
        RigidBody box;
        CHECK(fitRigidBodyToBounds(box, {-1, 0, -0.5f}, {1, 1.8f, 0.5f}) && box.halfExtent.y == 0.9f &&
                  box.center.y == 0.9f && box.center.x == 0,
              "a box fits bounds above its pivot: half 0.9 up, middle 0.9 up");
        RigidBody pill;
        pill.shape = PhysicsShape::Capsule;
        CHECK(fitRigidBodyToBounds(pill, {-0.3f, 0, -0.2f}, {0.3f, 1.8f, 0.2f}) && pill.radius == 0.3f &&
                  std::fabs(pill.halfHeight - 0.6f) < 1e-6f && std::fabs(pill.center.y - 0.9f) < 1e-6f,
              "a capsule is as wide as the widest side and as tall as the bounds");
        RigidBody bad;
        CHECK(!fitRigidBodyToBounds(bad, {1, 1, 1}, {-1, -1, -1}) && bad.halfExtent.x == 0.5f,
              "empty bounds fit nothing, and change nothing");
    }

    std::printf("-- pausing the simulation --\n");
    {
        // engSetSimulationPaused (WO-124, a pause menu): no step while paused,
        // frames and per-frame systems go on, no burst of steps after.
        struct Count { int n = 0; };
        Count fixedRuns, frameRuns;
        auto count = [](const EngSystemContext* c, const EngQueryBatch*) { ++static_cast<Count*>(c->user)->n; };
        EngSystem fixedSys = 0, frameSys = 0;
        EngSystemDesc fd = ENG_INIT(EngSystemDesc);
        fd.phase = ENG_PHASE_FIXED_UPDATE; fd.name = "test.pause.fixed"; fd.fn = count; fd.user = &fixedRuns;
        EngSystemDesc ud = ENG_INIT(EngSystemDesc);
        ud.phase = ENG_PHASE_UPDATE; ud.name = "test.pause.frame"; ud.fn = count; ud.user = &frameRuns;
        CHECK(engCreateSystem(world, &fd, &fixedSys) == ENG_OK && engCreateSystem(world, &ud, &frameSys) == ENG_OK,
              "a fixed-step system and a per-frame one");
        // A ball falling, far from everything else.
        uint32_t sphere = 0;
        engGetPrimitiveMesh(world, ENG_PRIMITIVE_SPHERE, &sphere);
        EngEntity ball = 0;
        engCreateEntity(world, "falling", &ball);
        const EngTransform bt = {{-300, 50, 0}, {0, 0, 0, 1}, {0.2f, 0.2f, 0.2f}};
        engAddComponent(world, ball, transform, &bt, sizeof bt);
        const EngMeshRenderer br{sphere, 0};
        engAddComponent(world, ball, engFindComponent(world, "core.MeshRenderer"), &br, sizeof br);
        engAddComponent(world, ball, engFindComponent(world, "core.RigidBody"), nullptr, 0);
        steps(engine, 10);
        auto ballY = [&] { EngTransform t{}; engGetComponent(world, ball, transform, &t, sizeof t); return t.position.y; };

        CHECK(engIsSimulationPaused(world) == ENG_FALSE, "a simulation starts unpaused");
        CHECK(engSetSimulationPaused(world, ENG_TRUE) == ENG_OK && engIsSimulationPaused(world) == ENG_TRUE, "paused");
        const float y0 = ballY();
        const uint64_t ticks0 = rt->simulationTicks();
        const int fixed0 = fixedRuns.n, frame0 = frameRuns.n;
        uint32_t pausedSteps = 0;
        for (int i = 0; i < 30; ++i) {
            EngStepInfo info = ENG_INIT(EngStepInfo);
            engStepWithDelta(engine, kDt, &info);
            pausedSteps += info.simulation_steps;
        }
        CHECK(pausedSteps == 0 && rt->simulationTicks() == ticks0, "thirty frames, no step (%u)", pausedSteps);
        CHECK(fixedRuns.n == fixed0 && ballY() == y0, "the fixed-step system did not run, and the ball hangs (%g)", ballY());
        CHECK(frameRuns.n == frame0 + 30, "the per-frame system ran each frame (%d)", frameRuns.n - frame0);
        CHECK(engSetSimulationPaused(world, ENG_TRUE) == ENG_OK, "paused again: fine");

        CHECK(engSetSimulationPaused(world, ENG_FALSE) == ENG_OK && engIsSimulationPaused(world) == ENG_FALSE, "resumed");
        EngStepInfo first = ENG_INIT(EngStepInfo);
        engStepWithDelta(engine, kDt, &first);
        CHECK(first.simulation_steps == 1 && fixedRuns.n == fixed0 + 1 && ballY() < y0,
              "the next frame is one step, not the pause's thirty (%u), and the ball falls again", first.simulation_steps);
        CHECK(engSetSimulationPaused(nullptr, ENG_TRUE) == ENG_ERROR_INVALID_ARGUMENT, "no world: refused");
        engDestroySystem(world, fixedSys);
        engDestroySystem(world, frameSys);
        engDestroyEntity(world, ball);
    }

    std::printf("-- a navigation mesh baked from the world --\n");
    {
        // engNavBuild (WO-124): nothing in the engine baked a mesh, so every
        // game's paths were empty. Here a floor and a wall across most of it,
        // a gap at x 202 to 210, the wall a cube fitted to its mesh and scaled.
        uint32_t cube = 0;
        engGetPrimitiveMesh(world, ENG_PRIMITIVE_CUBE, &cube);
        const EngComponent mr = engFindComponent(world, "core.MeshRenderer");
        const EngComponent rbc = engFindComponent(world, "core.RigidBody");
        auto solid = [&](EngVec3 at, EngVec3 scale, bool isStatic) {
            EngEntity e = 0;
            engCreateEntity(world, "solid", &e);
            const EngTransform st = {at, {0, 0, 0, 1}, scale};
            engAddComponent(world, e, transform, &st, sizeof st);
            const EngMeshRenderer r{cube, 0};
            engAddComponent(world, e, mr, &r, sizeof r);
            engAddComponent(world, e, rbc, nullptr, 0);   // a new one: fits the cube
            EngRigidBody b{};
            engGetComponent(world, e, rbc, &b, sizeof b);
            b.body_type = isStatic ? ENG_BODY_STATIC : ENG_BODY_DYNAMIC;
            engSetComponent(world, e, rbc, &b, sizeof b);
            return e;
        };
        solid({200, -0.5f, 0}, {10, 0.5f, 10}, true);    // the floor, its top at 0
        solid({196, 1.5f, 0}, {6, 1.5f, 0.5f}, true);    // the wall, x 190 to 202
        solid({206, 1, 0}, {4, 1, 0.5f}, false);         // dynamic, in the gap: not an obstacle
        CHECK(engNavBuild(world, nullptr) == ENG_OK && engNavReady(world) == ENG_TRUE, "baked with the defaults, and ready");
        EngVec3 pts[32];
        uint32_t n = 0;
        CHECK(engNavFindPath(world, {192, 0, -8}, {208, 0, 8}, pts, 32, &n) == ENG_OK && n >= 3,
              "a path across the wall: %u points", n);
        bool throughGap = false, throughWall = false;
        for (uint32_t i = 0; i + 1 < n; ++i) {
            if (pts[i].x >= 201.5f && std::fabs(pts[i].z) < 1.5f) throughGap = true;
            // A leg that crosses z 0 must cross it in the gap.
            if ((pts[i].z < 0) != (pts[i + 1].z < 0)) {
                const float t = pts[i].z / (pts[i].z - pts[i + 1].z);
                if (pts[i].x + t * (pts[i + 1].x - pts[i].x) < 202.0f) throughWall = true;
            }
        }
        CHECK(throughGap && !throughWall && n && std::fabs(pts[n - 1].x - 208) < 0.5f && std::fabs(pts[n - 1].z - 8) < 0.5f,
              "around the wall, through the gap, ending at the target (%g, %g)", n ? pts[n - 1].x : 0.f, n ? pts[n - 1].z : 0.f);
        EngVec3 on{};
        CHECK(engNavProject(world, {195, 1, -5}, &on) == ENG_OK && std::fabs(on.y) < 0.35f, "the floor's top projects at 0 (%g)", on.y);

        EngNavBuildDesc nd = ENG_INIT(EngNavBuildDesc);
        nd.agent_radius = 0.4f; nd.agent_height = 1.8f; nd.agent_max_climb = 0.4f; nd.agent_max_slope = 45; nd.cell_size = 0.25f;
        CHECK(engNavBuild(world, &nd) == ENG_OK && engNavReady(world) == ENG_TRUE, "baked again for a wider agent");
        EngNavBuildDesc bad = nd;
        bad.agent_radius = 0;
        CHECK(engNavBuild(world, &bad) == ENG_ERROR_INVALID_ARGUMENT, "a radius of 0: refused");
        bad = nd; bad.agent_max_slope = 90;
        CHECK(engNavBuild(world, &bad) == ENG_ERROR_INVALID_ARGUMENT, "a slope of 90: refused");
        bad = nd; bad.cell_size = std::nanf("");
        CHECK(engNavBuild(world, &bad) == ENG_ERROR_INVALID_ARGUMENT, "a cell that is not a number: refused");
        bad = nd; bad.struct_size = 8;
        CHECK(engNavBuild(world, &bad) == ENG_ERROR_INVALID_ARGUMENT, "a desc shorter than the first: refused");
        CHECK(engNavReady(world) == ENG_TRUE, "a refused bake leaves the mesh there was");
    }

    std::printf("-- a headless engStep paces to the simulation --\n");
    {
        // ENG_PACING_ENGINE with no window (WO-124): each frame ends when the
        // next step is due, so twenty frames are about twenty steps, in about
        // a third of a second. Spinning, they were a few milliseconds and no step.
        engStep(engine, nullptr);   // catches up the time since the last engStep (at most 50 ms)
        uint32_t ran = 0;
        const auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < 20; ++i) {
            EngStepInfo si = ENG_INIT(EngStepInfo);
            engStep(engine, &si);
            ran += si.simulation_steps;
        }
        const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        // At least a step a frame, and never ahead of real time. Not "as many
        // steps as the seconds": an OS that oversleeps (a loaded laptop slept
        // 16.7 ms for up to 115) makes frames past the 50 ms stall clamp,
        // and the simulation rightly falls behind the clock there.
        CHECK(ran >= 18 && ran <= took * 60.0 + 3.0, "twenty frames: %u steps in %.3f s", ran, took);
    }

    std::printf("-- animation --\n");
    {
        ScriptHost* host = rt->ctx().scriptHost;
        EngEntity zombie = 0;
        float seconds = 9.0f;
        engCreateEntity(world, "zombie", &zombie);
        CHECK(engPlayAnimation(world, zombie, "walk.fbx", 0.0f) == ENG_ERROR_NOT_FOUND &&
                  engGetAnimationDuration(world, zombie, &seconds) == ENG_ERROR_NOT_FOUND && seconds == 0.0f,
              "no animator in this host: NOT_FOUND, and the length is 0");
        {   // BUG-0153: the real service, and what the loader says of the model
            SkeletonRegistry skeletons;
            AnimClipRegistry clips;
            ClipLibrary lib;
            AnimService real;
            real.init(&skeletons, &clips, &lib, nullptr);
            host->setAnimService(&real);
            flecs::entity z(*engInternalWorldFlecs(world), zombie);
            CHECK(engPlayAnimation(world, zombie, "walk.fbx", 0.0f) == ENG_ERROR_NOT_FOUND, "no model: NOT_FOUND (%s)", engGetLastErrorMessage());
            z.set<SkinnedMesh>({});
            z.set<UnresolvedMesh>({"{}", "importing", true});
            CHECK(engPlayAnimation(world, zombie, "walk.fbx", 0.0f) == ENG_NOT_READY && engSetAnimationLooping(world, zombie, ENG_TRUE) == ENG_NOT_READY &&
                      engGetAnimationDuration(world, zombie, &seconds) == ENG_NOT_READY,
                  "its model still loading: NOT_READY (%s)", engGetLastErrorMessage());
            z.get_mut<UnresolvedMesh>().pending = false;
            CHECK(engPlayAnimation(world, zombie, "walk.fbx", 0.0f) == ENG_ERROR_NOT_FOUND, "it failed to load: NOT_FOUND (%s)", engGetLastErrorMessage());
            Skeleton sk;
            sk.bones.emplace_back();
            SkinnedMesh sm;
            sm.skeleton = skeletons.add(std::move(sk));
            z.set<SkinnedMesh>(sm);
            z.remove<UnresolvedMesh>();
            CHECK(engSetAnimationLooping(world, zombie, ENG_TRUE) == ENG_ERROR_NOT_FOUND && engGetAnimationDuration(world, zombie, &seconds) == ENG_ERROR_NOT_FOUND,
                  "loaded, with no clip: nothing to loop or measure");
            CHECK(engPlayAnimation(world, zombie, "walk.fbx", 0.0f) == ENG_ERROR_NOT_FOUND && std::strstr(engGetLastErrorMessage(), "walk.fbx"), "a clip that does not load: NOT_FOUND, naming it");
        }
        FakeAnim anim;
        host->setAnimService(&anim);
        CHECK(engPlayAnimation(world, zombie, "walk.fbx", 0.2f) == ENG_OK && anim.who == zombie && anim.clip == "walk.fbx" &&
                  anim.fade == 0.2f,
              "with one: the clip plays on the entity, with its fade");
        CHECK(engSetAnimationLooping(world, zombie, ENG_TRUE) == ENG_OK && anim.looping, "looping");
        CHECK(engGetAnimationDuration(world, zombie, &seconds) == ENG_OK && seconds == 2.5f, "and its length (%g)", seconds);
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

    std::printf("-- a made material, with no simulation --\n");
    {
        // A material is the engine's: made and released with no simulation
        // running, as a game builds its looks before the first step.
        rt->stopSimulation();
        CHECK(engSetSimulationPaused(world, ENG_TRUE) == ENG_ERROR_UNSUPPORTED && engIsSimulationPaused(world) == ENG_FALSE,
              "no simulation: nothing to pause");
        const EngMaterialDesc md{sizeof md, {1, 0.8f, 0.4f}, 0.5f, 0};
        uint32_t lamp = 0;
        CHECK(!rt->simulating(), "the simulation is stopped");
        CHECK(engCreateMaterial(world, &md, &lamp) == ENG_OK && lamp != 0, "made (%u)", lamp);
        CHECK(engUnloadMaterial(world, lamp) == ENG_OK, "and released");
    }

    engDestroySystem(world, sys);
    engDestroyWorld(world);
    engDestroyEngine(engine);
    std::printf(g_failures ? "\nFAILED: %d\n" : "\nall passed\n", g_failures);
    return g_failures ? 1 : 0;
}
