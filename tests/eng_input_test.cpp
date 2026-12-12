// eng_input_test: what a kit reads of the player's input (WO-111 step 3).
//   - pressed and released, in a frame with no step and in one with several
//   - the mouse look in an intent, whoever named the player and when
//   - a C system that reads intents: its take replays to the same world
//   - the phase after physics, which sees the step's own contacts
//   - a character moved at the wrong time is refused, not ignored
#include <eng/engine.h>
#include <engine/engine_api.h>

#include "capi/eng_internal.h"
#include "components/character_controller.h"
#include "components/entity_id.h"
#include "components/name.h"
#include "components/rigid_body.h"
#include "core/transform.h"
#include "plugins/jolt_plugin.h"
#include "runtime/input/input_manager.h"
#include "runtime/input/input_sources.h"
#include "project/project_scaffold.h"
#include "runtime/platform/headless_platform.h"
#include "runtime/runtime.h"
#include "runtime/take.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>

static int g_failures = 0;
#define CHECK(c, ...) do { const bool good_ = (c); std::printf(good_ ? "  ok    " : "  FAIL  "); std::printf(__VA_ARGS__); \
                           std::printf("\n"); if (!good_) ++g_failures; } while (0)

static constexpr float kDt = 1.0f / 60.0f;
static const char* kConfig = R"({"contexts":[{"name":"Gameplay","actions":[
  {"name":"Fire","type":"digital","bindings":["mouse:left"]},
  {"name":"Look","type":"axis2","bindings":["mouse:motion"]},
  {"name":"Move","type":"axis2","bindings":["key:W:+y","key:S:-y","key:D:+x","key:A:-x"]}]}]})";

// What one phase saw of Fire, added up.
struct Seen { int pressed = 0, released = 0, calls = 0; float lookX = 0; };
static void watch(const EngSystemContext* c, const EngQueryBatch*) {
    Seen* s = static_cast<Seen*>(c->user);
    EngActionState a = ENG_INIT(EngActionState);
    engGetActionState(c->world, "Fire", &a);
    ++s->calls;
    s->pressed += a.pressed != 0;
    s->released += a.released != 0;
    a = ENG_INIT(EngActionState);
    engGetActionState(c->world, "Look", &a);
    s->lookX += a.x;
}
static EngSystem system(EngWorld* w, const char* name, EngPhase phase, EngSystemFn fn, void* user) {
    EngSystemDesc d = ENG_INIT(EngSystemDesc);
    d.name = name; d.phase = phase; d.fn = fn; d.user = user;
    EngSystem s = 0;
    CHECK(engCreateSystem(w, &d, &s) == ENG_OK, "system %s", name);
    return s;
}

struct Walk { EngEntity who = 0; EngResult last = ENG_OK; };
static void walk(const EngSystemContext* c, const EngQueryBatch*) {
    Walk* k = static_cast<Walk*>(c->user);
    k->last = engMoveCharacter(c->world, k->who, 1.0f, 0.0f);
}

// A kit: finds the player, names it, and walks it by its intents alone.
struct Kit final : IEnginePlugin {
    EngineRuntime* rt; EngWorld* w = nullptr;
    EngEntity who = 0; uint32_t fire = 0, again = 0;
    float yaw = 0; int reads = 0, presses = 0, postReads = 0;
    EngResult named = ENG_ERROR_INTERNAL;
    explicit Kit(EngineRuntime* r) : rt(r) {}
    const char* name() const override { return "Kit"; }
    const char* version() const override { return "1"; }
    void onAttach(RuntimeContext&) override {}
    void onDetach() override {}
    void onUpdate(flecs::world&, float) override {}
    void onSimulationStart(flecs::world& world) override {
        yaw = 0; reads = presses = postReads = 0;
        w = engInternalAcquireKitWorld(rt, world);
        const uint64_t id[2] = {0x7A4E000000000001ull, 0};
        who = engFindEntityByStableId(w, id);
        engDeclareIntentAction(w, "Fire", &fire);
        engDeclareIntentAction(w, "Fire", &again);
        named = engSetLocalController(w, who);
        system(w, "kit.walk", ENG_PHASE_FIXED_UPDATE, &step, this);
        system(w, "kit.post", ENG_PHASE_POST_PHYSICS, &post, this);
    }
    void onSimulationStop() override { engInternalReleaseKitWorld(w); w = nullptr; }
    static void step(const EngSystemContext* c, const EngQueryBatch*) {
        Kit* k = static_cast<Kit*>(c->user);
        EngIntent in = ENG_INIT(EngIntent);
        if (engGetIntent(c->world, k->who, &in) != ENG_OK) return;
        ++k->reads;
        k->presses += (in.pressed & k->fire) != 0;
        k->yaw += in.look_dx * 0.01f;
        engMoveCharacter(c->world, k->who, std::sin(k->yaw) * 2.0f, in.held & k->fire ? 3.0f : 0.5f);
    }
    static void post(const EngSystemContext* c, const EngQueryBatch*) {
        Kit* k = static_cast<Kit*>(c->user);
        EngIntent in = ENG_INIT(EngIntent);
        k->postReads += engGetIntent(c->world, k->who, &in) == ENG_OK;
    }
};

// Contacts of one ball, as one phase sees them.
struct Hits { EngEntity ball = 0; EngComponent events = 0; int calls = 0, began = 0; uint64_t stream = 0, at = 0; float y = 0; };
static void hits(const EngSystemContext* c, const EngQueryBatch*) {
    Hits* h = static_cast<Hits*>(c->user);
    ++h->calls;
    const EngContact* r = nullptr;
    uint32_t n = 0;
    engGetEntityContacts(c->world, h->ball, &r, &n);
    for (uint32_t i = 0; i < n; ++i)
        if (r[i].kind == ENG_CONTACT_BEGAN && !h->began++) {
            EngCollisionEvents ev{};
            engGetComponent(c->world, h->ball, h->events, &ev, sizeof ev);
            h->stream = ev.tick;
            h->at = c->tick;
        }
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    EngineConfig cfg;
    cfg.openAssetDatabase = cfg.autoDetectProject = cfg.defaultScene = false;
    cfg.projectRoot = std::filesystem::temp_directory_path() / "eng_input_test";
    {   // a real project, made fresh: the runtime opens nothing else (WO-107)
        std::string why;
        std::filesystem::remove_all(cfg.projectRoot);
        if (!project::create(cfg.projectRoot, "EngInput", "empty", why)) {
            std::printf("  FAIL  the project could not be made: %s\n", why.c_str());
            return 1;
        }
    }
    EngineRuntime rt;
    if (!rt.init(cfg, std::make_unique<HeadlessPlatform>())) return 1;
    auto src = std::make_unique<input::ReplaySource>();
    input::ReplaySource* dev = src.get();
    dev->addDevice({1, hid::DeviceClass::Mouse, 0x1234, 0x5678, 42, "mouse"});
    rt.inputManager().initWithSource(std::move(src));
    rt.inputManager().loadConfigText(kConfig);
    rt.plugins().add(std::make_shared<JoltPlugin>());
    rt.attachPlugins();
    uint64_t stamp = 1;
    auto button = [&](int down) { dev->addEvent({stamp++, 1, hid::EventType::Button, 0, 0, down, 0}); };
    auto motion = [&](int dx) { dev->addEvent({stamp++, 1, hid::EventType::MouseMotion, 0, 0, dx, 0}); };

    rt.simWorld().entity().set<Transform>({{0, 1, 0}, {0, 0, 0, 1}, {1, 1, 1}}).set<Name>({"player"})
      .set<CharacterController>({}).set<EntityId>({0x7A4E000000000001ull});

    CHECK(rt.startSimulation(EngineRuntime::SimMode::Snapshot), "a session");
    EngWorld* w = engInternalAcquireKitWorld(&rt, rt.simWorld());
    CHECK(w != nullptr, "its world");
    Seen fixed, frame, late;
    system(w, "t.fixed", ENG_PHASE_FIXED_UPDATE, watch, &fixed);
    system(w, "t.frame", ENG_PHASE_UPDATE, watch, &frame);
    system(w, "t.late", ENG_PHASE_LATE_UPDATE, watch, &late);
    auto clear = [&] { fixed = frame = late = {}; };

    std::printf("-- pressed, in a frame with no step --\n");
    rt.tick(kDt);
    clear();
    button(1); motion(5);
    rt.tick(kDt);
    for (int i = 0; i < 3; ++i) rt.tick(kDt / 5);   // none of these steps
    CHECK(fixed.calls == 1 && fixed.pressed == 1, "the step saw one press (%d in %d steps)", fixed.pressed, fixed.calls);
    CHECK(frame.calls == 4 && frame.pressed == 1 && late.pressed == 1,
          "a frame system saw it once, not again in frames with no step (%d, %d)", frame.pressed, late.pressed);
    CHECK(frame.lookX == 5.0f, "and the mouse's movement once (%g)", frame.lookX);

    std::printf("-- pressed, in a frame with several steps --\n");
    clear();
    button(0); button(1); button(0); motion(3);
    rt.tick(3.0f * kDt + kDt / 2);
    CHECK(fixed.calls >= 3 && fixed.pressed == 1 && fixed.released == 1, "one step saw the click (%d pressed in %d steps)", fixed.pressed, fixed.calls);
    CHECK(frame.pressed == 1 && frame.released == 1 && late.pressed == 1, "a frame system saw it too (%d pressed, %d released)", frame.pressed, frame.released);
    CHECK(frame.lookX == 3.0f, "and the movement (%g)", frame.lookX);

    std::printf("-- the look in an intent --\n");
    const EngineEntity player = engineEntityFind("player");
    CHECK(player && engineIntentSetLocalController(player), "the player named after the session began, by the old table");
    struct Look { EngineEntity who; float sum = 0; int reads = 0; } look{player};
    system(w, "t.look", ENG_PHASE_FIXED_UPDATE, [](const EngSystemContext* c, const EngQueryBatch*) {
        Look* l = static_cast<Look*>(c->user);
        EngineIntent in{}; in.structSize = sizeof in;
        if (engineIntentGet(l->who, &in)) { l->sum += in.lookDx; ++l->reads; }
    }, &look);
    for (int i = 0; i < 4; ++i) { motion(10); rt.tick(kDt); }
    CHECK(look.reads >= 4 && look.sum == 40.0f, "its intents hold the mouse's movement (%g of 40, %d reads)", look.sum, look.reads);

    std::printf("-- what is pressed in a pause stays in the pause --\n");
    {
        // A pause menu (engSetSimulationPaused): its frame systems see the
        // click; the steps after it see neither the click nor the mouse.
        CHECK(engSetSimulationPaused(w, ENG_TRUE) == ENG_OK, "paused");
        clear();
        const float lookBefore = look.sum;
        motion(25); button(1);
        rt.tick(kDt);
        motion(25); button(0);
        rt.tick(kDt);
        CHECK(fixed.calls == 0 && frame.calls == 2 && frame.pressed == 1 && frame.released == 1,
              "no step; a frame system saw the click (%d steps, %d pressed)", fixed.calls, frame.pressed);
        CHECK(engSetSimulationPaused(w, ENG_FALSE) == ENG_OK, "resumed");
        clear();
        rt.tick(kDt); rt.tick(kDt);
        CHECK(fixed.calls == 2 && fixed.pressed == 0 && fixed.released == 0 && fixed.lookX == 0.0f,
              "the steps after saw no click and no movement (%d pressed, look %g)", fixed.pressed, fixed.lookX);
        CHECK(look.sum == lookBefore, "and no intent carried the pause's look (%g)", look.sum - lookBefore);
    }

    std::printf("-- a character moved at the wrong time --\n");
    Walk wrong{player}, right{player};
    system(w, "t.walk.frame", ENG_PHASE_UPDATE, walk, &wrong);
    system(w, "t.walk.fixed", ENG_PHASE_FIXED_UPDATE, walk, &right);
    rt.tick(kDt); rt.tick(kDt);
    CHECK(right.last == ENG_OK, "in FIXED_UPDATE it walks (%d)", (int)right.last);
    CHECK(wrong.last == ENG_ERROR_REFUSED, "in UPDATE it is refused (%d)", (int)wrong.last);

    std::printf("-- the phase after physics --\n");
    {
        EngTransform t = {{20, 0, 20}, {0, 0, 0, 1}, {1, 1, 1}};
        EngEntity floor = 0, ball = 0;
        const EngComponent tc = engFindComponent(w, "core.Transform"), rc = engFindComponent(w, "core.RigidBody");
        EngRigidBody rb{};
        engCreateEntity(w, "floor", &floor);
        engAddComponent(w, floor, tc, &t, sizeof t);
        engAddComponent(w, floor, rc, nullptr, 0);
        engGetComponent(w, floor, rc, &rb, sizeof rb);
        rb.body_type = ENG_BODY_STATIC;
        engSetComponent(w, floor, rc, &rb, sizeof rb);
        t.position.y = 3.0f;
        engCreateEntity(w, "ball", &ball);
        engAddComponent(w, ball, tc, &t, sizeof t);
        engAddComponent(w, ball, rc, nullptr, 0);
        static Hits before, after;   // the systems run until the session ends
        before = after = Hits{ball, engFindComponent(w, "core.CollisionEvents")};
        system(w, "t.hits.before", ENG_PHASE_FIXED_UPDATE, hits, &before);
        system(w, "t.hits.after", ENG_PHASE_POST_PHYSICS, hits, &after);
        static Walk post;
        post.who = player;
        system(w, "t.walk.post", ENG_PHASE_POST_PHYSICS, walk, &post);
        for (int i = 0; i < 90; ++i) rt.tick(kDt);
        CHECK(after.calls == before.calls && after.calls >= 89, "once a step, like FIXED_UPDATE (%d, %d)", after.calls, before.calls);
        CHECK(after.began >= 1 && after.at == after.stream, "it sees the landing in its own step (step %llu, seen in %llu)",
              (unsigned long long)after.stream, (unsigned long long)after.at);
        CHECK(before.began >= 1 && before.at == before.stream + 1, "FIXED_UPDATE sees it one step later (%llu)", (unsigned long long)before.at);
        CHECK(post.last == ENG_ERROR_REFUSED, "a character is not steered there (%d)", (int)post.last);
    }

    std::printf("-- intents, through the C API --\n");
    {
        uint32_t bit = 9;
        EngIntent in = ENG_INIT(EngIntent);
        in.held = 7;
        CHECK(engGetIntent(w, player, &in) == ENG_ERROR_NOT_FOUND && in.held == 0, "no step running: not found, and cleared");
        CHECK(engGetIntent(w, player, nullptr) == ENG_ERROR_INVALID_ARGUMENT, "out NULL: refused");
        CHECK(engDeclareIntentAction(w, "", &bit) == ENG_ERROR_INVALID_ARGUMENT && bit == 0, "no name: refused");
        CHECK(engDeclareIntentAction(w, "Fire", nullptr) == ENG_ERROR_INVALID_ARGUMENT, "nowhere to put the bit: refused");
        CHECK(engSetLocalController(w, 0) == ENG_OK && rt.localController() == 0, "nobody, by 0");
        CHECK(engSetLocalController(w, 0xFFFFFFFFull) < 0, "an entity that is not there: refused");
        EngEntity fresh = 0;
        engCreateEntity(w, "fresh", &fresh);
        CHECK(engSetLocalController(w, fresh) == ENG_OK && rt.localController() != 0, "a new entity is given the stable id it needs");
        struct { EngIntent in; uint32_t canary; } small;
        std::memset(&small, 0xEE, sizeof small);
        small.in.struct_size = 8;
        engGetIntent(w, fresh, &small.in);
        CHECK(small.in.struct_size == 8 && small.in.move_x == 0.0f && small.in.held == 0xEEEEEEEEu && small.canary == 0xEEEEEEEEu,
              "an older caller's struct is not written past its size");
        EngResult r = ENG_OK;
        char name[16];
        int got = 0;
        for (int i = 0; i < 40; ++i) {
            std::snprintf(name, sizeof name, "A%d", i);
            if ((r = engDeclareIntentAction(w, name, &bit)) != ENG_OK) break;
            ++got;
        }
        CHECK(got == 32 && r == ENG_ERROR_REFUSED && bit == 0, "32 actions, and the next is refused (%d)", got);
        double x = 0, y = 0, x2 = 0, y2 = 0;
        engGetLookTotal(w, &x, &y);
        motion(6);
        rt.tick(kDt);
        float dx = 0, dy = 0;
        engReadLookDelta(w, &dx, &dy);
        CHECK(engGetLookTotal(w, &x2, &y2) == ENG_OK && x2 - x == 6.0, "the look total is not drained by another reader (%g)", x2 - x);
    }
    engInternalReleaseKitWorld(w);
    rt.stopSimulation();
    rt.setLocalController(0);

    std::printf("-- a take of a C kit replays --\n");
    {
        auto kit = std::make_shared<Kit>(&rt);
        rt.plugins().add(kit);
        CHECK(rt.startSimulation(EngineRuntime::SimMode::Snapshot) && rt.startTakeRecording(), "recording");
        CHECK(kit->named == ENG_OK && kit->fire == 1u && kit->again == 1u, "the player named, and one bit for one name");
        for (int i = 0; i < 120; ++i) {
            motion(i % 40 < 20 ? 7 : -6);
            if (i % 10 == 0) button(1);
            if (i % 10 == 4) button(0);
            rt.tick(kDt);
        }
        const take::Take t = rt.stopTakeRecording();
        const float yaw = kit->yaw;
        const int presses = kit->presses;
        CHECK(kit->reads >= 118 && kit->postReads == kit->reads && presses >= 11 && yaw != 0.0f,
              "the kit had an intent each step, and after physics too (%d, %d; %d presses)", kit->reads, kit->postReads, presses);
        rt.stopSimulation();
        rt.setLocalController(0);

        CHECK(rt.startReplay(t), "the replay starts");
        for (size_t i = 0; i < t.ticks.size(); ++i) {
            motion(50);                         // the live mouse, which must not matter
            if (i % 3 == 0) button(i % 2);
            rt.tick(kDt);
        }
        const auto st = rt.replayStatus();
        CHECK(st.complete && st.firstDivergentTick == 0 && st.ticksCompared == t.ticks.size(),
              "every step came out the same (%llu of %zu, first different %llu)", (unsigned long long)st.ticksCompared,
              t.ticks.size(), (unsigned long long)st.firstDivergentTick);
        CHECK(kit->yaw == yaw && kit->presses == presses, "and the kit was told the same (%g, %g)", kit->yaw, yaw);
        rt.stopSimulation();
    }
    rt.shutdown();
    std::printf(g_failures ? "%d FAILED\n" : "all passed\n", g_failures);
    return g_failures != 0;
}
