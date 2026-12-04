// ── eng_world_scene_test — a C API component in scenes and in the sim hash ───
// WO-073. What eng_world_test (plain C) cannot see from C: a component a kit
// registers through engRegisterComponent is saved and loaded with scenes field
// by field under its name, an entity field is saved as the target's stable id
// and linked again on load, a value it cannot read keeps the default, and the
// determinism gate classifies and hashes it (field by field, never padding).
// A BLOB field (part 2) saves its bytes as base64, loads into a blob of its
// own, and hashes by its bytes, never by its handle.
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include <eng/engine.h>
#include <nlohmann/json.hpp>

#include "capi/eng_internal.h"
#include "components/character_state.h"
#include "components/entity_id_util.h"
#include "components/name.h"
#include "components/prev_transform.h"
#include "runtime/runtime.h"
#include "runtime/sim_hash.h"
#include "scene/entity_serializer.h"

namespace { int g_failures = 0; }
#define CHECK(c, ...) do { if (!(c)) { std::printf("  FAIL  " __VA_ARGS__); std::printf("  (%s:%d)\n", __FILE__, __LINE__); ++g_failures; } \
                           else { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); } } while (0)

using nlohmann::json;
using namespace EntitySerde;

struct Thruster {
    float    thrust;
    uint32_t armed;       // BOOL32
    EngEntity target;
    float    dir[4];      // VEC4
    char     label[16];   // FIXED_STRING
};
struct Route {
    EngBlob  points;      // BLOB
    float    width;
    uint32_t pad;
};

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("eng_world_scene_test\n");

    EngEngineDesc ed = ENG_INIT(EngEngineDesc);
    ed.api_version = ENG_API_VERSION;
    EngEngine* engine = nullptr;
    EngWorld* world = nullptr;
    CHECK(engCreateEngine(&ed, &engine) == ENG_OK && engCreateWorld(engine, nullptr, &world) == ENG_OK, "an engine and its world");

    const EngFieldDesc fields[] = {
        {"thrust", ENG_FIELD_F32,          offsetof(Thruster, thrust), 1, 0},
        {"armed",  ENG_FIELD_BOOL32,       offsetof(Thruster, armed),  1, 0},
        {"target", ENG_FIELD_ENTITY,       offsetof(Thruster, target), 1, 0},
        {"dir",    ENG_FIELD_VEC4,         offsetof(Thruster, dir),    1, 0},
        {"label",  ENG_FIELD_FIXED_STRING, offsetof(Thruster, label),  16, 0},
    };
    Thruster defaults{};
    defaults.thrust = 7.5f;
    EngComponentDesc d = ENG_INIT(EngComponentDesc);
    d.name = "apollo.Thruster";
    d.size = sizeof(Thruster);
    d.align = alignof(Thruster);
    d.fields = fields;
    d.field_count = 5;
    d.defaults = &defaults;
    EngComponent thruster = 0;
    CHECK(engRegisterComponent(world, &d, &thruster) == ENG_OK, "a kit's component with every kind of field this version saves");

    EngEntity a = 0, b = 0;
    engCreateEntity(world, "lander", &a);
    engCreateEntity(world, "target", &b);
    Thruster t{};
    t.thrust = 2500.0f;
    t.armed = 1;
    t.target = b;
    t.dir[0] = 0; t.dir[1] = 1; t.dir[2] = 0; t.dir[3] = 0.5f;
    std::strcpy(t.label, "descent");
    CHECK(engAddComponent(world, a, thruster, &t, sizeof t) == ENG_OK, "set on an entity, naming another entity");

    const EngFieldDesc routeFields[] = {
        {"points", ENG_FIELD_BLOB, offsetof(Route, points), 1, 0},
        {"width",  ENG_FIELD_F32,  offsetof(Route, width),  1, 0},
    };
    EngComponentDesc rd = ENG_INIT(EngComponentDesc);
    rd.name = "apollo.Route"; rd.size = sizeof(Route); rd.align = alignof(Route);
    rd.fields = routeFields; rd.field_count = 2;
    EngComponent route = 0;
    CHECK(engRegisterComponent(world, &rd, &route) == ENG_OK, "a kit's component with a BLOB field");
    const unsigned char pts[] = {'a', 'b', 'c', 0x00, 0xFF};
    EngBlob blob = 0;
    engCreateBlob(world, pts, sizeof pts, &blob);
    Route r{blob, 1.5f, 0};
    CHECK(engAddComponent(world, a, route, &r, sizeof r) == ENG_OK, "holding a blob of five bytes, a NUL and 0xFF among them");

    // A transient component: runtime state, never saved, still simulated.
    struct Plan { float until; uint32_t step; };
    const EngFieldDesc planFields[] = {
        {"until", ENG_FIELD_F32, offsetof(Plan, until), 1, 0},
        {"step", ENG_FIELD_U32, offsetof(Plan, step), 1, 0},
    };
    EngComponentDesc pd = ENG_INIT(EngComponentDesc);
    pd.name = "apollo.Plan";
    pd.size = sizeof(Plan);
    pd.align = alignof(Plan);
    pd.fields = planFields;
    pd.field_count = 2;
    pd.flags = ENG_COMPONENT_TRANSIENT;
    EngComponent plan = 0;
    CHECK(engRegisterComponent(world, &pd, &plan) == ENG_OK, "a transient component (ENG_COMPONENT_TRANSIENT)");
    Plan pl{3.0f, 2};
    CHECK(engAddComponent(world, a, plan, &pl, sizeof pl) == ENG_OK, "on the same entity");
    // An engine component set through the C API is the engine's, saved as such.
    const EngComponent camera = engFindComponent(world, "core.Camera");
    EngCamera cam{};
    CHECK(engAddComponent(world, a, camera, nullptr, 0) == ENG_OK && engGetComponent(world, a, camera, &cam, sizeof cam) == ENG_OK,
          "a core.Camera, with the engine's defaults");
    cam.fov_degrees = 75.0f;
    CHECK(engSetComponent(world, a, camera, &cam, sizeof cam) == ENG_OK, "its field of view set to 75");

    flecs::world& w = engInternalRuntime(engine)->simWorld();
    assignMissingIds(w);   // as every scene save does first
    SerdeContext ctx;
    ctx.mode = SerdeMode::Disk;
    const json savedA = saveEntity(flecs::entity(w, a), ctx);
    const json savedB = saveEntity(flecs::entity(w, b), ctx);
    const json& th = savedA["apollo.Thruster"];
    CHECK(!savedA.contains("apollo.Plan"), "the transient component is not saved: %s", savedA.dump().c_str());
    {
        bool fov75 = false;
        for (const auto& [k, v] : savedA.items())
            if (v.is_object() && v.contains("fov") && v["fov"] == 75.0) fov75 = true;
        CHECK(fov75, "the camera is saved by the engine, its fov 75: %s", savedA.dump().c_str());
    }
    const uint64_t bStable = ensureEntityId(flecs::entity(w, b));
    CHECK(th.is_object() && th["thrust"] == 2500.0 && th["armed"] == true && th["label"] == "descent"
          && th["dir"] == json::array({0.0, 1.0, 0.0, 0.5}) && th["target"] == bStable,
          "saved field by field under its name, the target as its stable id: %s", th.dump().c_str());
    CHECK(savedA["apollo.Route"]["points"] == "YWJjAP8=" && savedA["apollo.Route"]["width"] == 1.5,
          "a blob saved as its bytes in base64: %s", savedA["apollo.Route"].dump().c_str());

    // Load both into the world again, as a scene loader does: refs linked once all exist.
    std::vector<SerdeContext::EntityRef> refs;
    SerdeContext lctx;
    lctx.mode = SerdeMode::Disk;
    lctx.entityRefs = &refs;
    json sa = savedA, sb = savedB;
    sa["id"] = 900001; sb["id"] = 900002;
    sa["apollo.Thruster"]["target"] = 900002;     // the copy names the copy
    sa["apollo.Thruster"]["thrust"] = "not a number";   // unreadable: the default
    flecs::entity la = createEntity(w, sa, lctx, IdPolicy::Preserve);
    flecs::entity lb = createEntity(w, sb, lctx, IdPolicy::Preserve);
    resolveEntityRefs(w, lctx);
    Thruster back{};
    CHECK(engGetComponent(world, la.id(), thruster, &back, sizeof back) == ENG_OK && back.target == lb.id()
          && back.armed == 1 && std::strcmp(back.label, "descent") == 0 && back.dir[3] == 0.5f,
          "loaded back, the entity field linked to the loaded target");
    CHECK(back.thrust == 7.5f, "a value it cannot read keeps the registered default (%.1f)", back.thrust);
    Route rb{};
    const void* bp = nullptr;
    uint32_t bn = 0;
    CHECK(engGetComponent(world, la.id(), route, &rb, sizeof rb) == ENG_OK && rb.points && rb.points != blob
          && engGetBlob(world, rb.points, &bp, &bn) == ENG_OK && bn == sizeof pts && std::memcmp(bp, pts, bn) == 0,
          "loaded into a blob of its own, the same five bytes");
    {
        json sc = savedA;
        sc["id"] = 900003;
        sc.erase("apollo.Thruster");
        sc["apollo.Route"]["points"] = "not base64!";
        std::vector<SerdeContext::EntityRef> refs2;
        SerdeContext c2;
        c2.mode = SerdeMode::Disk;
        c2.entityRefs = &refs2;
        flecs::entity lc = createEntity(w, sc, c2, IdPolicy::Preserve);
        Route rc{};
        CHECK(engGetComponent(world, lc.id(), route, &rc, sizeof rc) == ENG_OK && rc.points == 0 && rc.width == 1.5f,
              "text that is not base64 keeps the default (no blob), and the rest loads");
        engDestroyEntity(world, lc.id());
    }

    // The determinism gate: classified, and hashed by value.
    std::vector<std::string> unclassified;
    const bool covered = simhash::auditCoverage(w, unclassified);
    CHECK(covered, "the sim hash's audit finds nothing unclassified (%zu)", unclassified.size());
    const uint64_t h0 = simhash::hashWorld(w);
    t.thrust = 2501.0f;
    engSetComponent(world, a, thruster, &t, sizeof t);
    const uint64_t h1 = simhash::hashWorld(w);
    t.thrust = 2500.0f;
    engSetComponent(world, a, thruster, &t, sizeof t);
    CHECK(h0 != h1 && simhash::hashWorld(w) == h0, "a field change changes the world's hash, and setting it back restores it");
    const unsigned char other[] = {'a', 'b', 'd', 0x00, 0xFF};
    engSetBlob(world, blob, other, sizeof other);
    const uint64_t h2 = simhash::hashWorld(w);
    EngBlob same = 0;
    engCreateBlob(world, pts, sizeof pts, &same);
    r.points = same;   // a new handle with the first bytes; the changed one is freed
    engSetComponent(world, a, route, &r, sizeof r);
    CHECK(h2 != h0 && simhash::hashWorld(w) == h0, "a blob's bytes reach the hash; its handle does not");
    pl.step = 3;
    engSetComponent(world, a, plan, &pl, sizeof pl);
    const uint64_t h3 = simhash::hashWorld(w);
    pl.step = 2;
    engSetComponent(world, a, plan, &pl, sizeof pl);
    CHECK(h3 != h0 && simhash::hashWorld(w) == h0, "a transient component is still simulation state: it reaches the hash");


    // ── A vector read as SchemaBuilder reads one (review, 2026-11-28) ───────
    // dynamic_schema.h says its rules are SchemaBuilder's, and the scene format
    // promises short arrays fill what they can: [1, 2] into a VEC4 is
    // (1, 2, default, default), and a bad element keeps only its own default.
    {
        std::vector<SerdeContext::EntityRef> refs3;
        SerdeContext c3; c3.mode = SerdeMode::Disk; c3.entityRefs = &refs3;
        json sv = savedA;
        sv["id"] = 900010;
        sv.erase("apollo.Route");
        sv["apollo.Thruster"]["dir"] = json::array({1.0, 2.0});
        flecs::entity sh = createEntity(w, sv, c3, IdPolicy::Preserve);
        json sw = savedA;
        sw["id"] = 900011;
        sw.erase("apollo.Route");
        sw["apollo.Thruster"]["dir"] = json::array({3.0, "x", 5.0, 6.0});
        flecs::entity bad = createEntity(w, sw, c3, IdPolicy::Preserve);
        resolveEntityRefs(w, c3);
        Thruster s1{}, s2{};
        engGetComponent(world, sh.id(), thruster, &s1, sizeof s1);
        engGetComponent(world, bad.id(), thruster, &s2, sizeof s2);
        CHECK(s1.dir[0] == 1.0f && s1.dir[1] == 2.0f && s1.dir[2] == 0.0f && s1.dir[3] == 0.0f,
              "a short array fills what it has, the rest default (%g %g %g %g)", s1.dir[0], s1.dir[1], s1.dir[2], s1.dir[3]);
        CHECK(s2.dir[0] == 3.0f && s2.dir[1] == 0.0f && s2.dir[2] == 5.0f && s2.dir[3] == 6.0f,
              "an element that is not a number keeps its own default (%g %g %g %g)", s2.dir[0], s2.dir[1], s2.dir[2], s2.dir[3]);
    }

    // ── What a kit made goes when it stops, slot reused or not (review) ─────
    // WO-094: a kit's queries are destroyed at its stop. The second Play reuses
    // the slots the first one freed.
    {
        static const int kitA = 0;
        const EngQueryTerm term = ENG_TERM(thruster, ENG_ACCESS_READ, Thruster);
        EngQueryDesc qd = ENG_INIT(EngQueryDesc);
        qd.terms = &term; qd.term_count = 1;
        for (int play = 1; play <= 2; ++play) {
            const void* was = engInternalSetOwner(world, &kitA);
            EngQuery q = 0;
            engCreateQuery(world, &qd, &q);
            engInternalSetOwner(world, was);
            const uint32_t dropped = engInternalDropOwned(world, &kitA);
            EngQueryIter* it = nullptr;
            const EngResult r = engQueryBegin(world, q, &it);
            if (it) engQueryEnd(it);
            CHECK(dropped == 1 && r == ENG_ERROR_STALE_HANDLE,
                  "play %d: the kit's query is destroyed at its stop (dropped %u)", play, dropped);
        }
    }

    // ── A character's settings are saved, what physics found is not (BUG-0150) ──
    {
        EngEntity pc = 0;
        engCreateEntity(world, "pc", &pc);
        const EngComponent cc = engFindComponent(world, "core.CharacterController"), cs = engFindComponent(world, "core.CharacterState");
        EngCharacterController set{};
        set.radius = 0.4f; set.height = 2.0f; set.foot_offset = 0.9f;
        engAddComponent(world, pc, cc, &set, sizeof set);
        // Physics writes core.CharacterState through the engine's C++; the C
        // API refuses it (WO-113), so it is written here the same way.
        EngCharacterState found{};
        found.grounded = 1;
        ecs_set_id(w.c_ptr(), pc, w.id<CharacterState>(), sizeof found, &found);
        CHECK(engHasComponent(world, pc, cs), "a character with a foot offset, standing");
        SerdeContext cx;
        cx.mode = SerdeMode::Disk;
        json sv = saveEntity(flecs::entity(w, pc), cx);
        sv["id"] = 900077;
        flecs::entity back = createEntity(w, sv, cx, IdPolicy::Preserve);
        EngCharacterController got{};
        engGetComponent(world, back.id(), cc, &got, sizeof got);
        CHECK(got.foot_offset == 0.9f && got.height == 2.0f, "the foot offset is saved (%g)", got.foot_offset);
        CHECK(!engHasComponent(world, back.id(), cs), "whether it stood is not: %s", sv.dump().c_str());
    }

    // ── A clone: a spawner's template (WO-096 part 3) ───────────────────────
    {
        flecs::entity src(w, a);
        src.set<PrevTransform>({});   // as the runtime gives a moving entity
        const EngComponent tf = engFindComponent(world, "core.Transform");
        EngTransform pose = {{3, 0, 4}, {0, 0, 0, 1}, {1, 1, 1}};
        engAddComponent(world, a, tf, &pose, sizeof pose);
        uint64_t sidA[2] = {0, 0};
        engGetEntityStableId(world, a, sidA);
        EngEntity c = 0;
        CHECK(engCloneEntity(world, a, "lander copy", &c) == ENG_OK && c && c != a, "a clone of the lander");
        Thruster ct{};
        Route cr{}, ar{};
        Plan cp{};
        EngCamera cc{};
        EngTransform ctf{};
        CHECK(engGetComponent(world, c, thruster, &ct, sizeof ct) == ENG_OK && ct.thrust == t.thrust && ct.target == b &&
                  engGetComponent(world, c, plan, &cp, sizeof cp) == ENG_OK && cp.step == pl.step &&
                  engGetComponent(world, c, camera, &cc, sizeof cc) == ENG_OK && cc.fov_degrees == 75.0f &&
                  engGetComponent(world, c, tf, &ctf, sizeof ctf) == ENG_OK && ctf.position.x == 3.0f,
              "every component copied, values included: a kit's, a transient one, the engine's");
        engGetComponent(world, a, route, &ar, sizeof ar);
        engGetComponent(world, c, route, &cr, sizeof cr);
        const void* p1 = nullptr; const void* p2 = nullptr;
        uint32_t n1 = 0, n2 = 0;
        CHECK(cr.points && cr.points != ar.points && engGetBlob(world, cr.points, &p2, &n2) == ENG_OK &&
                  engGetBlob(world, ar.points, &p1, &n1) == ENG_OK && n1 == n2 && std::memcmp(p1, p2, n1) == 0,
              "a blob field gets a blob of its own, the same bytes");
        uint64_t sidC[2] = {0, 0};
        engGetEntityStableId(world, c, sidC);
        CHECK(sidC[0] && sidC[0] != sidA[0], "a stable id of its own");
        CHECK(!flecs::entity(w, c).has<PrevTransform>(), "no interpolation history: drawn where it is placed");
        char nm[32];
        CHECK(engGetEntityName(world, c, nm, sizeof nm, &n1) == ENG_OK && std::strcmp(nm, "lander copy") == 0,
              "named as asked");
        EngEntity c2 = 0;
        CHECK(engCloneEntity(world, a, nullptr, &c2) == ENG_OK && engGetEntityName(world, c2, nm, sizeof nm, &n1) == ENG_OK &&
                  std::strcmp(nm, "lander") == 0,
              "with no name, the source's");
        engDestroyEntity(world, c2);
        engDestroyEntity(world, a);
        CHECK(engGetBlob(world, cr.points, &p2, &n2) == ENG_OK && n2 == sizeof pts, "the source destroyed: the copy's blob lives on");
        CHECK(engCloneEntity(world, a, nullptr, &c2) == ENG_ERROR_STALE_HANDLE, "a destroyed source is refused");
    }

    engDestroyWorld(world);
    engDestroyEngine(engine);
    std::printf(g_failures ? "\nFAILED: %d\n" : "\nall passed\n", g_failures);
    return g_failures ? 1 : 0;
}
