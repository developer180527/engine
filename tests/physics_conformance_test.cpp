// physics_conformance_test — EnginePhysicsProviderV1, as an executable
// specification (WO-074, DR-0038).
//
// Every provider built into the engine runs the same checks, through its table
// alone: Jolt and the null provider today. What a provider must do follows from
// what it claims:
//   - every provider: the table's shape; refusals by name (E_INVALID,
//     E_NOT_FOUND) with nothing changed; stale handles; rows walked by the
//     stride it is given; paged reads that end with a short page; teleports
//     and impulses; out-structs written only up to the caller's size; memory
//     through the host's allocator;
//   - ENGINE_PHYSICS_CAP_SIMULATES: a box falls onto a floor, touches it once,
//     sleeps, and then reads back as unmoved; a kinematic body reaches its
//     target and stays; a ray hits the floor; no contact is reported twice when
//     the world is grown under it;
//   - without it: nothing moves, no contact, every ray misses;
//   - ENGINE_PHYSICS_CAP_DETERMINISTIC: two instances fed the same calls end
//     bit-identical;
//   - ENGINE_PHYSICS_CAP_CHARACTERS: a character stands on the floor, walks,
//     and keeps only the turn about up (BUG-0059); without it the group is NULL.
//   - ENGINE_PHYSICS_CAP_SENSORS (with SIMULATES): a body falls through a
//     sensor and a character walks through one, each reported entering once
//     and leaving once, asleep or not; a ray passes through it (WO-126).
#include <engine/engine_physics_provider.h>

#include "core/jobs/jobs.h"
#include "physics/physics_host_services.h"

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <map>
#include <utility>
#include <vector>

namespace { int g_failures = 0; }
#define CHECK(c, ...) do { if (!(c)) { std::printf("  FAIL  " __VA_ARGS__); std::printf("  (line %d)\n", __LINE__); ++g_failures; } \
                           else { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); } } while (0)

namespace {

// The engine's host services, counting the provider's allocations.
std::atomic<uint64_t> g_allocs{0};
EnginePhysicsHostServices g_real;
EnginePhysicsHostServices countingHost() {
    g_real = physics::hostServices();
    EnginePhysicsHostServices h = g_real;
    h.alloc = [](void* ud, uint64_t n, uint64_t a) { ++g_allocs; return g_real.alloc(ud, n, a); };
    h.realloc = [](void* ud, void* p, uint64_t n, uint64_t a) { ++g_allocs; return g_real.realloc(ud, p, n, a); };
    return h;
}

EnginePhysicsDesc worldDesc() {
    EnginePhysicsDesc d{};
    d.structSize = sizeof d;
    d.gravity[1] = -9.81f;
    return d;
}

EnginePhysicsBodyDesc box(uint32_t motion, float y, uint64_t user, float half = 0.5f) {
    EnginePhysicsBodyDesc d{};
    d.structSize = sizeof d;
    d.motion = motion;
    d.shape = ENGINE_PHYSICS_SHAPE_BOX;
    d.halfExtent[0] = d.halfExtent[1] = d.halfExtent[2] = half;
    d.mass = 1.0f;
    d.restitution = 0.0f;
    d.friction = 0.6f;
    d.gravityFactor = 1.0f;
    d.position[1] = y;
    d.rotation[3] = 1.0f;
    d.userId = user;
    return d;
}
EnginePhysicsBodyDesc floorAt0(uint64_t user) {
    EnginePhysicsBodyDesc d = box(ENGINE_PHYSICS_MOTION_STATIC, -0.5f, user);
    d.halfExtent[0] = d.halfExtent[2] = 20.0f;
    return d;
}

EnginePhysicsBodyState stateOf(const EnginePhysicsProviderV1* t, void* w, EnginePhysicsBodyId b) {
    EnginePhysicsBodyState s{};
    t->getBodyState(w, &b, 1, &s, sizeof s);
    return s;
}

// Every row of a paged read, with the page size given.
template <class Row, class F>
std::vector<Row> readAll(F read, uint32_t page) {
    std::vector<Row> out, buf(page);
    for (int guard = 0; guard < 100000; ++guard) {
        const uint32_t n = read(buf.data(), page);
        out.insert(out.end(), buf.begin(), buf.begin() + n);
        if (n < page) break;
    }
    return out;
}
std::vector<EnginePhysicsBodyState> moved(const EnginePhysicsProviderV1* t, void* w, uint32_t flags = 0, uint32_t page = 64) {
    return readAll<EnginePhysicsBodyState>([&](EnginePhysicsBodyState* o, uint32_t m) {
        return t->readBodies(w, flags, o, m, (uint32_t)sizeof *o); }, page);
}
std::vector<EnginePhysicsContact> contacts(const EnginePhysicsProviderV1* t, void* w) {
    return readAll<EnginePhysicsContact>([&](EnginePhysicsContact* o, uint32_t m) {
        return t->readContacts(w, o, m, (uint32_t)sizeof *o); }, 64);
}
void steps(const EnginePhysicsProviderV1* t, void* w, int n) { for (int i = 0; i < n; ++i) t->step(w, 1.0f / 60.0f); }

uint32_t count(const std::vector<EnginePhysicsContact>& cs, uint64_t a, uint64_t b, uint32_t began) {
    uint32_t n = 0;
    for (const auto& c : cs)
        if (c.began == began && ((c.userA == a && c.userB == b) || (c.userA == b && c.userB == a))) ++n;
    return n;
}

void run(const EnginePhysicsProviderV1* t) {
    std::printf("\n== %s ==\n", t ? t->name : "(null table)");
    if (!t) { CHECK(false, "the table exists"); return; }
    const bool sim = t->caps & ENGINE_PHYSICS_CAP_SIMULATES;
    const bool chars = t->caps & ENGINE_PHYSICS_CAP_CHARACTERS;
    const bool det = t->caps & ENGINE_PHYSICS_CAP_DETERMINISTIC;
    const bool sensors = (t->caps & ENGINE_PHYSICS_CAP_SENSORS) && sim;
    std::printf("  caps:%s%s%s%s\n", sim ? " simulates" : "", chars ? " characters" : "", det ? " deterministic" : "",
                sensors ? " sensors" : "");

    std::printf("-- the table --\n");
    CHECK(t->structSize == sizeof(EnginePhysicsProviderV1) && t->version == ENGINE_PHYSICS_PROVIDER_V && t->name,
          "its size, version and name");
    const bool allCore = t->create && t->destroy && t->createBody && t->destroyBody && t->writeBodies && t->step &&
                         t->readBodies && t->readContacts && t->getBodyState && t->raycast && t->readBounds &&
                         t->getStats && t->setParam;
    CHECK(allCore, "every function of the core group");
    const bool anyChar = t->createCharacter || t->destroyCharacter || t->writeCharacters || t->readCharacters;
    const bool allChar = t->createCharacter && t->destroyCharacter && t->writeCharacters && t->readCharacters;
    CHECK(chars ? allChar : !anyChar, "the character group: all there with the cap, all NULL without");
    if (!allCore) return;

    std::printf("-- create --\n");
    const EnginePhysicsHostServices host = countingHost();
    const EnginePhysicsDesc desc = worldDesc();
    void* w = nullptr;
    CHECK(t->create(nullptr, &host, &w) == ENGINE_PHYSICS_E_INVALID && !w, "no desc: E_INVALID");
    CHECK(t->create(&desc, nullptr, &w) == ENGINE_PHYSICS_E_INVALID && !w, "no host: E_INVALID");
    CHECK(t->create(&desc, &host, &w) == ENGINE_PHYSICS_OK && w, "made");
    EnginePhysicsStats st{};
    st.structSize = sizeof st;
    t->getStats(w, &st);
    CHECK(st.bodies == 0 && st.capacityBodies == 0, "nothing sized before any content (WO-050): capacity %u", st.capacityBodies);

    std::printf("-- bodies --\n");
    EnginePhysicsBodyId bad = 0;
    EnginePhysicsBodyDesc wrong = box(7, 0, 1);
    CHECK(t->createBody(w, &wrong, &bad) == ENGINE_PHYSICS_E_INVALID && bad == 0, "an unknown motion: E_INVALID");
    const uint64_t allocsBefore = g_allocs.load();
    EnginePhysicsBodyId floor = 0, cube = 0, kin = 0;
    EnginePhysicsBodyDesc fd = floorAt0(100);
    CHECK(t->createBody(w, &fd, &floor) == ENGINE_PHYSICS_OK && floor, "a static floor");
    EnginePhysicsBodyDesc cd = box(ENGINE_PHYSICS_MOTION_DYNAMIC, 3.0f, 101);
    CHECK(t->createBody(w, &cd, &cube) == ENGINE_PHYSICS_OK && cube && cube != floor, "a dynamic box above it");
    EnginePhysicsBodyDesc kd = box(ENGINE_PHYSICS_MOTION_KINEMATIC, 1.0f, 102);
    kd.position[0] = 10.0f;
    CHECK(t->createBody(w, &kd, &kin) == ENGINE_PHYSICS_OK && kin, "a kinematic box");
    if (sim) CHECK(g_allocs.load() > allocsBefore, "its memory through the host's allocator (%llu calls)",
                   (unsigned long long)(g_allocs.load() - allocsBefore));
    t->getStats(w, &st);
    CHECK(st.bodies == 3, "three bodies counted");
    EnginePhysicsBodyState s0 = stateOf(t, w, cube);
    CHECK(s0.body == cube && s0.userId == 101 && std::fabs(s0.position[1] - 3.0f) < 1e-5f, "its state: where it was made, its user id");
    const EnginePhysicsBodyId ghost = 0xdead;
    CHECK(stateOf(t, w, ghost).body == 0, "an unknown body's state row: body 0");
    CHECK(t->destroyBody(w, ghost) == ENGINE_PHYSICS_E_NOT_FOUND, "destroying an unknown body: E_NOT_FOUND");
    CHECK(t->step(w, 0.0f) == ENGINE_PHYSICS_E_INVALID, "a step of 0 s: E_INVALID");

    std::printf("-- the first steps --\n");
    // Steps before any moved-only read, as the engine runs (it reads with
    // READ_ALL): the first moved-only read still includes what moved. A
    // provider may track nothing until asked, and answer that read with
    // every dynamic body, which "may have moved".
    steps(t, w, 5);
    const auto m0 = moved(t, w);
    bool cubeInFirst = false, noStatic = true;
    for (const auto& r : m0) { cubeInFirst |= r.body == cube; noStatic &= r.body != floor && r.body != kin; }
    if (sim) CHECK(cubeInFirst && noStatic, "the first moved-only read, after untracked steps, has the falling box "
                                            "and no static or kinematic body (%zu rows)", m0.size());
    else CHECK(noStatic, "the first moved-only read has no static or kinematic body (%zu rows)", m0.size());
    steps(t, w, 30);
    const EnginePhysicsBodyState s1 = stateOf(t, w, cube);
    const auto m1 = moved(t, w);
    if (sim) {
        CHECK(s1.position[1] < 2.9f, "the box falls: y %g", s1.position[1]);
        bool cubeThere = false, onlyDynamic = true;
        for (const auto& r : m1) { cubeThere |= r.body == cube; onlyDynamic &= r.body == cube; }
        CHECK(cubeThere && onlyDynamic, "read back as moved, and only it (%zu rows)", m1.size());
    } else {
        CHECK(s1.position[1] == 3.0f && m1.empty(), "nothing falls, nothing reads back as moved");
    }
    steps(t, w, 400);
    const EnginePhysicsBodyState s2 = stateOf(t, w, cube);
    const auto c1 = contacts(t, w);
    if (sim) {
        CHECK(std::fabs(s2.position[1] - 0.5f) < 0.05f, "it rests on the floor: y %g", s2.position[1]);
        CHECK(count(c1, 100, 101, 1) == 1, "the contact began once, by user ids (%zu contacts)", c1.size());
        // The begin's payload (WO-052): a unit normal from A towards B, the
        // point between them (the floor's top, y 0), and the speed of a 2.5 m
        // fall, about 7 m/s. An end carries none.
        int payloads = 0, wrong = 0;
        for (const auto& c : c1) {
            if (!((c.userA == 100 && c.userB == 101) || (c.userA == 101 && c.userB == 100))) continue;
            const float len = std::sqrt(c.normal[0] * c.normal[0] + c.normal[1] * c.normal[1] + c.normal[2] * c.normal[2]);
            const float towardsB = c.userA == 100 ? c.normal[1] : -c.normal[1];   // the box is above the floor
            if (c.began) {
                ++payloads;
                wrong += !(std::fabs(len - 1.0f) < 1e-3f && towardsB > 0.99f && std::fabs(c.point[1]) < 0.05f &&
                           c.speed > 5.0f && c.speed < 9.0f);
            } else {
                wrong += len != 0.0f || c.speed != 0.0f;
            }
        }
        CHECK(payloads >= 1 && wrong == 0, "a begin says where (the floor's top), which way (A towards B) and how hard "
              "(the fall's speed); an end says nothing (%d wrong)", wrong);
        CHECK(!(s2.flags & ENGINE_PHYSICS_STATE_F_ACTIVE), "and it sleeps");
        (void)moved(t, w);
        steps(t, w, 10);
        CHECK(moved(t, w).empty(), "asleep, it reads back as unmoved: nothing crosses for it");
    } else {
        CHECK(c1.empty(), "no contacts");
    }

    std::printf("-- writes --\n");
    EnginePhysicsBodyWrite rows[3]{};
    rows[0].body = ghost; rows[0].op = ENGINE_PHYSICS_WRITE_TELEPORT;
    rows[1].body = cube; rows[1].op = ENGINE_PHYSICS_WRITE_TELEPORT;
    rows[1].position[0] = 5.0f; rows[1].position[1] = 4.0f; rows[1].rotation[3] = 1.0f;
    rows[2].body = kin; rows[2].op = 99;
    const EnginePhysicsResult wr = t->writeBodies(w, rows, 3, sizeof(EnginePhysicsBodyWrite));
    CHECK(wr != ENGINE_PHYSICS_OK, "an unknown body and an unknown op are reported (%d)", wr);
    const EnginePhysicsBodyState s3 = stateOf(t, w, cube);
    CHECK(s3.position[0] == 5.0f && s3.position[1] == 4.0f && s3.linearVelocity[1] == 0.0f,
          "and the good row still applied: teleported, velocity zero");
    const auto m3 = moved(t, w);
    CHECK(m3.size() == 1 && m3[0].body == cube, "a teleport reads back as moved");

    // A padded row: the provider walks by the stride, not its sizeof.
    struct Padded { EnginePhysicsBodyWrite row; uint8_t future[24]; };
    Padded pr[2]{};
    pr[0].row.body = cube; pr[0].row.op = ENGINE_PHYSICS_WRITE_ADD_IMPULSE; pr[0].row.vector[0] = 2.0f;
    std::memset(pr[0].future, 0xAB, sizeof pr[0].future);
    pr[1].row.body = cube; pr[1].row.op = ENGINE_PHYSICS_WRITE_ADD_IMPULSE; pr[1].row.vector[2] = 3.0f;
    CHECK(t->writeBodies(w, &pr[0].row, 2, sizeof(Padded)) == ENGINE_PHYSICS_OK, "rows with a larger stride");
    const EnginePhysicsBodyState s4 = stateOf(t, w, cube);
    CHECK(std::fabs(s4.linearVelocity[0] - 2.0f) < 1e-3f && std::fabs(s4.linearVelocity[2] - 3.0f) < 1e-3f,
          "both impulses applied, by the stride: v (%g, %g)", s4.linearVelocity[0], s4.linearVelocity[2]);

    EnginePhysicsBodyWrite target{};
    target.body = kin; target.op = ENGINE_PHYSICS_WRITE_MOVE_KINEMATIC;
    target.position[0] = 10.0f; target.position[1] = 2.0f; target.rotation[3] = 1.0f;
    t->writeBodies(w, &target, 1, sizeof target);
    steps(t, w, 1);
    const EnginePhysicsBodyState k1 = stateOf(t, w, kin);
    steps(t, w, 10);
    const EnginePhysicsBodyState k2 = stateOf(t, w, kin);
    CHECK(std::fabs(k1.position[1] - 2.0f) < 1e-3f && std::fabs(k2.position[1] - 2.0f) < 1e-3f,
          "a kinematic target is reached in a step and kept: y %g, then %g", k1.position[1], k2.position[1]);

    std::printf("-- queries --\n");
    EnginePhysicsRay rays[3]{};
    rays[0].origin[0] = -3.0f; rays[0].origin[1] = 5.0f; rays[0].direction[1] = -2.0f; rays[0].maxDistance = 50.0f;
    rays[1].origin[1] = 5.0f; rays[1].maxDistance = 50.0f;   // no direction
    rays[2].origin[0] = -3.0f; rays[2].origin[1] = 5.0f; rays[2].direction[1] = 1.0f; rays[2].maxDistance = 50.0f;
    EnginePhysicsRayHit hits[3];
    std::memset(hits, 0x5A, sizeof hits);
    CHECK(t->raycast(w, rays, 3, sizeof(EnginePhysicsRay), hits, sizeof(EnginePhysicsRayHit)) == ENGINE_PHYSICS_OK, "three rays");
    if (sim)
        CHECK(hits[0].body == floor && hits[0].userId == 100 && std::fabs(hits[0].distance - 5.0f) < 1e-3f &&
                  hits[0].normal[1] > 0.99f,
              "down onto the floor: its user id, 5 m, the normal up (%g)", hits[0].distance);
    else
        CHECK(hits[0].body == 0 && hits[0].distance == 0.0f, "misses: no shapes");
    CHECK(hits[1].body == 0 && hits[1].distance == 0.0f && hits[2].body == 0,
          "a ray with no direction, and one into the sky, miss with a zeroed row");

    std::printf("-- paging --\n");
    std::vector<EnginePhysicsBodyId> many;
    for (int i = 0; i < 10; ++i) {
        EnginePhysicsBodyDesc d = box(ENGINE_PHYSICS_MOTION_DYNAMIC, 2.0f + i, 200 + i, 0.2f);
        d.position[0] = -10.0f;
        EnginePhysicsBodyId b = 0;
        t->createBody(w, &d, &b);
        many.push_back(b);
    }
    const auto all = moved(t, w, ENGINE_PHYSICS_READ_ALL, 3);
    CHECK(all.size() == 11, "READ_ALL in pages of 3: every dynamic body once (%zu of 11)", all.size());
    const auto all2 = moved(t, w, ENGINE_PHYSICS_READ_ALL, 3);
    CHECK(all2.size() == 11, "and a second pass starts again");

    std::printf("-- stats --\n");
    struct Guarded { EnginePhysicsStats s; uint32_t guard; } g{};
    std::memset(&g, 0xCD, sizeof g);
    g.s.structSize = 8;
    t->getStats(w, &g.s);
    const unsigned char* raw = reinterpret_cast<const unsigned char*>(&g.s);
    bool untouched = true;
    for (size_t i = 8; i < sizeof g; ++i) untouched &= raw[i] == 0xCD;
    CHECK(untouched && g.s.bodies == 13, "an 8-byte stats struct: 8 bytes written, no more (%u bodies)", g.s.bodies);
    const EnginePhysicsResult pr2 = t->setParam(w, 0, 0x12345678u, 1.0);
    CHECK(pr2 == ENGINE_PHYSICS_OK || pr2 == ENGINE_PHYSICS_E_UNSUPPORTED, "an unknown param: OK or E_UNSUPPORTED");

    std::printf("-- destroy --\n");
    CHECK(t->destroyBody(w, many[3]) == ENGINE_PHYSICS_OK, "a body destroyed");
    CHECK(t->destroyBody(w, many[3]) == ENGINE_PHYSICS_E_NOT_FOUND && stateOf(t, w, many[3]).body == 0,
          "its handle, stale: E_NOT_FOUND, an empty state row");
    EnginePhysicsBodyWrite stale{};
    stale.body = many[3]; stale.op = ENGINE_PHYSICS_WRITE_SET_VELOCITY;
    CHECK(t->writeBodies(w, &stale, 1, sizeof stale) == ENGINE_PHYSICS_E_NOT_FOUND, "a write to it: E_NOT_FOUND");

    if (sim) {
        std::printf("-- a reader of the first contact row --\n");
        // A reader built before WO-052 passes the 24-byte stride: it gets the
        // first four fields of each row and nothing is written past them.
        {
            EnginePhysicsBodyId drop = 0;
            EnginePhysicsBodyDesc dd = box(ENGINE_PHYSICS_MOTION_DYNAMIC, 0.8f, 200);
            dd.position[0] = -12.0f;
            t->createBody(w, &dd, &drop);
            steps(t, w, 30);
            uint8_t rows[24 * 16 + 8];
            std::memset(rows, 0xAB, sizeof rows);
            const uint32_t n = t->readContacts(w, reinterpret_cast<EnginePhysicsContact*>(rows), 16,
                                               ENGINE_PHYSICS_CONTACT_SIZE_V1);
            int found = 0;
            for (uint32_t i = 0; i < n; ++i) {
                uint64_t a = 0, b = 0;
                uint32_t began = 0;
                std::memcpy(&a, rows + 24 * i, 8);
                std::memcpy(&b, rows + 24 * i + 8, 8);
                std::memcpy(&began, rows + 24 * i + 16, 4);
                found += began == 1 && ((a == 100 && b == 200) || (a == 200 && b == 100));
            }
            bool untouched = true;
            for (size_t i = 24 * (size_t)n; i < sizeof rows; ++i) untouched &= rows[i] == 0xAB;
            CHECK(n >= 1 && n < 16 && found == 1 && untouched, "at stride 24: the begin, by ids, and not a byte past "
                  "the rows (%u rows)", n);
            CHECK(t->readContacts(w, reinterpret_cast<EnginePhysicsContact*>(rows), 16, 16) == 0,
                  "a stride shorter than the first row: nothing");
        }

        std::printf("-- the world grown under a contact --\n");
        // A box resting on the floor, then enough bodies to grow the world:
        // the rebuild re-adds everything, and must report no contact twice.
        EnginePhysicsBodyId rest = 0;
        EnginePhysicsBodyDesc rd = box(ENGINE_PHYSICS_MOTION_DYNAMIC, 0.6f, 300);
        rd.position[0] = 12.0f;
        t->createBody(w, &rd, &rest);
        steps(t, w, 20);
        const auto before = contacts(t, w);
        CHECK(count(before, 100, 300, 1) == 1, "the new box touches the floor");
        t->getStats(w, &st);
        const uint32_t rebuildsBefore = st.rebuilds;
        for (int i = 0; i < 1100; ++i) {
            EnginePhysicsBodyDesc d = box(ENGINE_PHYSICS_MOTION_STATIC, 50.0f, 1000 + i, 0.1f);
            d.position[0] = 100.0f + (float)i;
            EnginePhysicsBodyId b = 0;
            t->createBody(w, &d, &b);
        }
        t->getStats(w, &st);
        steps(t, w, 20);
        const auto after = contacts(t, w);
        CHECK(st.rebuilds > rebuildsBefore, "the world was grown (%u rebuilds, %u bodies)", st.rebuilds, st.capacityBodies);
        CHECK(count(after, 100, 300, 1) == 0 && count(after, 100, 300, 0) == 0,
              "and the resting contact was not reported again, begun or ended (%zu contacts)", after.size());

#if defined(NDEBUG)
        std::printf("-- the contact cache overflows in a step --\n");
        // 64 spheres all overlapping: about 2 000 touching pairs against a
        // cache planned for 64 movable bodies. The step that overflows grows
        // the world, and the grown world reports again what it touches: every
        // pair must still begin once and end once, alternating.
        void* w2 = nullptr;
        t->create(&desc, &host, &w2);
        for (int i = 0; i < 64; ++i) {
            EnginePhysicsBodyDesc d = box(ENGINE_PHYSICS_MOTION_DYNAMIC, 5.0f + 0.01f * (float)(i % 4), 5000 + i);
            d.shape = ENGINE_PHYSICS_SHAPE_SPHERE;
            d.radius = 1.0f;
            d.gravityFactor = 0.0f;
            d.position[0] = 0.01f * (float)(i % 8);
            d.position[2] = 0.01f * (float)(i / 8);
            EnginePhysicsBodyId b = 0;
            t->createBody(w2, &d, &b);
        }
        std::map<std::pair<uint64_t, uint64_t>, bool> touching;
        uint32_t twice = 0, endedUnbegun = 0, began = 0;
        for (int s = 0; s < 30; ++s) {
            steps(t, w2, 1);
            for (const EnginePhysicsContact& c : contacts(t, w2)) {
                bool& on = touching[std::minmax(c.userA, c.userB)];
                if (c.began) { twice += on; on = true; ++began; }
                else { endedUnbegun += !on; on = false; }
            }
        }
        t->getStats(w2, &st);
        CHECK(st.overflowSteps > 0 && st.rebuilds > 0, "the cache overflowed and the world grew (%llu overflow steps, %u rebuilds)",
              (unsigned long long)st.overflowSteps, st.rebuilds);
        CHECK(twice == 0 && endedUnbegun == 0,
              "no pair began while touching or ended while apart (%u begun twice, %u ended unbegun, of %u begins)",
              twice, endedUnbegun, began);
        t->destroy(w2);
#else
        // Jolt asserts on an overflowing step where NDEBUG is not defined
        // (JPH_DEBUG turns its asserts on): the case runs in release builds.
        std::printf("-- the contact cache overflows in a step: skipped, a debug build's Jolt asserts on overflow --\n");
#endif
    }

    if (chars) {
        std::printf("-- characters --\n");
        EnginePhysicsCharacterDesc chd{};
        chd.structSize = sizeof chd;
        chd.radius = 0.3f; chd.height = 1.8f; chd.maxSlopeDeg = 45; chd.stepHeight = 0.3f; chd.mass = 70; chd.gravityScale = 1;
        chd.position[0] = -6.0f; chd.position[1] = 0.5f; chd.userId = 400;
        EnginePhysicsCharacterId ch = 0;
        CHECK(t->createCharacter(w, &chd, &ch) == ENGINE_PHYSICS_OK && ch, "a character");
        steps(t, w, 60);
        EnginePhysicsCharacterState cs[4]{};
        uint32_t n = t->readCharacters(w, cs, 4, sizeof cs[0]);
        CHECK(n == 1 && cs[0].userId == 400 && (cs[0].flags & ENGINE_PHYSICS_CHAR_F_GROUNDED) &&
                  std::fabs(cs[0].position[1]) < 0.05f,
              "it stands on the floor, grounded: feet at y %g", n ? cs[0].position[1] : -1.0f);
        EnginePhysicsCharacterWrite cw[2]{};
        cw[0].character = ch; cw[0].op = ENGINE_PHYSICS_CHAR_SET_MOVE; cw[0].vector[0] = 2.0f;
        // Yaw 90 degrees and pitch 45: only the yaw is kept.
        const float s45 = std::sin(0.3926991f), c45 = std::cos(0.3926991f), s90 = std::sin(0.7853982f), c90 = std::cos(0.7853982f);
        // q = yaw(90) * pitch(45)
        const float qx = c90 * s45, qy = s90 * c45, qz = -s90 * s45, qw = c90 * c45;
        cw[1].character = ch; cw[1].op = ENGINE_PHYSICS_CHAR_SET_ROTATION;
        cw[1].vector[0] = qx; cw[1].vector[1] = qy; cw[1].vector[2] = qz; cw[1].vector[3] = qw;
        CHECK(t->writeCharacters(w, cw, 2, sizeof cw[0]) == ENGINE_PHYSICS_OK, "walk, and turn with a pitch in it");
        steps(t, w, 30);
        n = t->readCharacters(w, cs, 4, sizeof cs[0]);
        CHECK(n == 1 && cs[0].position[0] > -5.2f, "it walked: x %g after 0.5 s at 2 m/s", cs[0].position[0]);
        CHECK(std::fabs(cs[0].rotation[0]) < 1e-4f && std::fabs(cs[0].rotation[2]) < 1e-4f &&
                  std::fabs(std::fabs(cs[0].rotation[1]) - s90) < 1e-3f,
              "it holds only the turn about up (%g %g %g %g)", cs[0].rotation[0], cs[0].rotation[1], cs[0].rotation[2], cs[0].rotation[3]);
        CHECK(t->destroyCharacter(w, ch) == ENGINE_PHYSICS_OK && t->destroyCharacter(w, ch) == ENGINE_PHYSICS_E_NOT_FOUND,
              "destroyed, then stale");

        // A character at rest, in a world where nothing else moves: a
        // provider may skip its update (Jolt does), so what would break if
        // a skip were wrong is driven here.
        std::printf("-- a character at rest --\n");
        void* w3 = nullptr;
        CHECK(t->create(&desc, &host, &w3) == ENGINE_PHYSICS_OK && w3, "a world with a floor and a platform");
        EnginePhysicsBodyDesc fd3 = floorAt0(500);
        EnginePhysicsBodyDesc pd = box(ENGINE_PHYSICS_MOTION_STATIC, 1.5f, 501, 1.0f);   // top at y 2.5
        EnginePhysicsBodyId floor3 = 0, platform = 0;
        t->createBody(w3, &fd3, &floor3);
        t->createBody(w3, &pd, &platform);
        chd.position[0] = 0.0f; chd.position[1] = 3.0f; chd.userId = 600;
        EnginePhysicsCharacterId rest = 0;
        CHECK(t->createCharacter(w3, &chd, &rest) == ENGINE_PHYSICS_OK && rest, "a character dropped onto the platform");
        steps(t, w3, 120);
        n = t->readCharacters(w3, cs, 4, sizeof cs[0]);
        const float restY = n ? cs[0].position[1] : -1.0f;
        CHECK(n == 1 && (cs[0].flags & ENGINE_PHYSICS_CHAR_F_GROUNDED) && std::fabs(restY - 2.5f) < 0.05f,
              "it stands on the platform: feet at y %g", restY);
        steps(t, w3, 120);
        n = t->readCharacters(w3, cs, 4, sizeof cs[0]);
        CHECK(n == 1 && (cs[0].flags & ENGINE_PHYSICS_CHAR_F_GROUNDED) && cs[0].position[1] == restY &&
                  cs[0].position[0] == 0.0f,
              "two seconds later it has not moved and is still grounded (y %g)", n ? cs[0].position[1] : -1.0f);
        cw[0] = EnginePhysicsCharacterWrite{};
        cw[0].character = rest; cw[0].op = ENGINE_PHYSICS_CHAR_SET_MOVE; cw[0].vector[2] = 1.0f;
        t->writeCharacters(w3, cw, 1, sizeof cw[0]);
        steps(t, w3, 30);
        cw[0].vector[2] = 0.0f;
        t->writeCharacters(w3, cw, 1, sizeof cw[0]);
        n = t->readCharacters(w3, cs, 4, sizeof cs[0]);
        CHECK(n == 1 && cs[0].position[2] > 0.3f, "told to walk, it walks at once: z %g after 0.5 s at 1 m/s",
              n ? cs[0].position[2] : -1.0f);
        steps(t, w3, 120);   // at rest again
        CHECK(t->destroyBody(w3, platform) == ENGINE_PHYSICS_OK, "the platform under it removed");
        steps(t, w3, 120);
        n = t->readCharacters(w3, cs, 4, sizeof cs[0]);
        CHECK(n == 1 && std::fabs(cs[0].position[1]) < 0.05f && (cs[0].flags & ENGINE_PHYSICS_CHAR_F_GROUNDED),
              "it fell to the floor: feet at y %g", n ? cs[0].position[1] : -1.0f);
        // A static body teleported from under a resting character: nothing
        // awake, and the character falls.
        EnginePhysicsBodyDesc pd2 = box(ENGINE_PHYSICS_MOTION_STATIC, 1.5f, 503, 1.0f);
        pd2.position[0] = 8.0f;
        EnginePhysicsBodyId platform2 = 0;
        t->createBody(w3, &pd2, &platform2);
        chd.position[0] = 8.0f; chd.position[1] = 3.0f; chd.userId = 601;
        EnginePhysicsCharacterId rest2 = 0;
        t->createCharacter(w3, &chd, &rest2);
        steps(t, w3, 240);   // both at rest
        auto feetOf = [&](uint64_t user) {
            EnginePhysicsCharacterState all[4]{};
            const uint32_t k = t->readCharacters(w3, all, 4, sizeof all[0]);
            for (uint32_t i = 0; i < k; ++i) if (all[i].userId == user) return all[i].position[1];
            return -100.0f;
        };
        CHECK(std::fabs(feetOf(601) - 2.5f) < 0.05f, "a second character at rest on a second platform: y %g", feetOf(601));
        EnginePhysicsBodyWrite tw{};
        tw.body = platform2; tw.op = ENGINE_PHYSICS_WRITE_TELEPORT;
        tw.position[0] = 30.0f; tw.position[1] = 1.5f; tw.rotation[3] = 1.0f;
        CHECK(t->writeBodies(w3, &tw, 1, sizeof tw) == ENGINE_PHYSICS_OK, "its platform teleported away");
        steps(t, w3, 120);
        CHECK(std::fabs(feetOf(601)) < 0.05f, "it fell to the floor: feet at y %g", feetOf(601));
        t->destroy(w3);
    }
    t->destroy(w);

    if (sensors) {
        std::printf("-- sensors --\n");
        void* w4 = nullptr;
        CHECK(t->create(&desc, &host, &w4) == ENGINE_PHYSICS_OK && w4, "a world with a floor");
        EnginePhysicsBodyDesc fd4 = floorAt0(700);
        EnginePhysicsBodyId floor4 = 0, trigger = 0, crate = 0;
        t->createBody(w4, &fd4, &floor4);
        // A 2 m cube standing on the floor at x 10: y 0 to 2.
        EnginePhysicsBodyDesc sd = box(ENGINE_PHYSICS_MOTION_STATIC, 1.0f, 701, 1.0f);
        sd.position[0] = 10.0f;
        sd.flags = ENGINE_PHYSICS_BODY_F_SENSOR;
        CHECK(t->createBody(w4, &sd, &trigger) == ENGINE_PHYSICS_OK && trigger, "a static sensor");
        EnginePhysicsBodyDesc cd = box(ENGINE_PHYSICS_MOTION_DYNAMIC, 5.0f, 702, 0.5f);
        cd.position[0] = 10.0f;
        t->createBody(w4, &cd, &crate);
        std::vector<EnginePhysicsContact> seen;
        auto run = [&](int n) { for (int i = 0; i < n; ++i) { steps(t, w4, 1); const auto c = contacts(t, w4); seen.insert(seen.end(), c.begin(), c.end()); } };
        run(240);
        const EnginePhysicsBodyState cs4 = stateOf(t, w4, crate);
        CHECK(std::fabs(cs4.position[1] - 0.5f) < 0.05f, "a crate dropped onto it falls through to the floor: y %g", cs4.position[1]);
        CHECK(count(seen, 701, 702, 1) == 1 && count(seen, 701, 702, 0) == 0,
              "it entered the sensor once and has not left (%u in, %u out)", count(seen, 701, 702, 1), count(seen, 701, 702, 0));
        CHECK(count(seen, 702, 700, 1) == 1, "and touched the floor once");
        CHECK(count(seen, 701, 700, 1) == 0, "the sensor reports nothing of the static floor");
        bool shaped = false;
        for (const auto& c : seen)
            if (c.began && c.userA == 701 && c.userB == 702)
                shaped = std::fabs(c.point[0] - 10.0f) < 0.05f && c.normal[0] == 0 && c.normal[1] == 0 && c.normal[2] == 0 && c.speed == 0;
        CHECK(shaped, "the sensor is userA, the crate userB, the point the crate's position");
        CHECK(!(stateOf(t, w4, crate).flags & ENGINE_PHYSICS_STATE_F_ACTIVE), "the crate is asleep");
        seen.clear();
        run(120);
        CHECK(seen.empty(), "asleep inside it: nothing more reported (%zu)", seen.size());

        EnginePhysicsRay ray{};
        ray.origin[0] = 10.8f; ray.origin[1] = 5.0f; ray.direction[1] = -1.0f; ray.maxDistance = 10.0f;
        EnginePhysicsRayHit hit{};
        t->raycast(w4, &ray, 1, sizeof ray, &hit, sizeof hit);
        CHECK(hit.userId == 700 && std::fabs(hit.point[1]) < 0.01f, "a ray passes through the sensor to the floor (user %llu)",
              (unsigned long long)hit.userId);

        EnginePhysicsBodyWrite tw{};
        tw.body = crate; tw.op = ENGINE_PHYSICS_WRITE_TELEPORT;
        tw.position[0] = 20.0f; tw.position[1] = 0.5f; tw.rotation[3] = 1.0f;
        t->writeBodies(w4, &tw, 1, sizeof tw);
        run(2);
        CHECK(count(seen, 701, 702, 0) == 1, "teleported out: it left");

        if (chars) {
            EnginePhysicsCharacterDesc chd{};
            chd.structSize = sizeof chd;
            chd.radius = 0.3f; chd.height = 1.8f; chd.maxSlopeDeg = 45; chd.stepHeight = 0.3f; chd.mass = 70; chd.gravityScale = 1;
            chd.position[0] = 6.0f; chd.position[1] = 0.05f; chd.userId = 800;
            EnginePhysicsCharacterId walker = 0;
            t->createCharacter(w4, &chd, &walker);
            run(60);
            seen.clear();
            CHECK(count(seen, 701, 800, 1) == 0, "a character standing outside it is not in it");
            EnginePhysicsCharacterWrite cw{};
            cw.character = walker; cw.op = ENGINE_PHYSICS_CHAR_SET_MOVE; cw.vector[0] = 3.0f;
            t->writeCharacters(w4, &cw, 1, sizeof cw);
            run(120);   // 2 s at 3 m/s: from x 6, through 9 to 11, to 12
            cw.vector[0] = 0.0f;
            t->writeCharacters(w4, &cw, 1, sizeof cw);
            run(30);
            EnginePhysicsCharacterState st[2]{};
            t->readCharacters(w4, st, 2, sizeof st[0]);
            CHECK(st[0].position[0] > 11.5f, "a character walks through it, not stopped: x %g", st[0].position[0]);
            CHECK(count(seen, 701, 800, 1) == 1 && count(seen, 701, 800, 0) == 1,
                  "it entered once and left once (%u in, %u out)", count(seen, 701, 800, 1), count(seen, 701, 800, 0));
            bool order = false;
            for (const auto& c : seen) if (c.userA == 701 && c.userB == 800) { order = c.began == 1; break; }
            CHECK(order, "in before out");
            // Standing still, inside: teleported in, then nothing moves.
            cw.op = ENGINE_PHYSICS_CHAR_TELEPORT;
            cw.vector[0] = 10.0f; cw.vector[1] = 0.05f; cw.vector[2] = 0.0f;
            t->writeCharacters(w4, &cw, 1, sizeof cw);
            seen.clear();
            run(120);
            CHECK(count(seen, 701, 800, 1) == 1 && count(seen, 701, 800, 0) == 0, "teleported in and resting there: in, once");
            CHECK(t->destroyCharacter(w4, walker) == ENGINE_PHYSICS_OK, "the character destroyed inside it");
            seen.clear();
            run(10);
            CHECK(count(seen, 701, 800, 0) == 0, "ends silently, as a destroyed body's contacts do");
        }
        CHECK(t->destroyBody(w4, trigger) == ENGINE_PHYSICS_OK, "the sensor destroyed");
        run(10);
        t->destroy(w4);
    }

    if (det) {
        std::printf("-- determinism --\n");
        auto scene = [&](void*& world) {
            t->create(&desc, &host, &world);
            EnginePhysicsBodyDesc f2 = floorAt0(1);
            EnginePhysicsBodyId id;
            t->createBody(world, &f2, &id);
            for (int i = 0; i < 40; ++i) {
                EnginePhysicsBodyDesc d = box(ENGINE_PHYSICS_MOTION_DYNAMIC, 1.0f + i * 0.9f, 10 + i, 0.4f);
                d.position[0] = (float)(i % 3) * 0.3f;
                d.position[2] = (float)(i % 5) * 0.2f;
                t->createBody(world, &d, &id);
            }
            steps(t, world, 240);
        };
        void* a = nullptr;
        void* b = nullptr;
        scene(a);
        scene(b);
        const auto ra = moved(t, a, ENGINE_PHYSICS_READ_ALL), rb = moved(t, b, ENGINE_PHYSICS_READ_ALL);
        bool same = ra.size() == rb.size() && ra.size() == 40;
        for (size_t i = 0; same && i < ra.size(); ++i)
            same = std::memcmp(ra[i].position, rb[i].position, sizeof ra[i].position) == 0 &&
                   std::memcmp(ra[i].rotation, rb[i].rotation, sizeof ra[i].rotation) == 0;
        CHECK(same, "two instances, the same 41 bodies and 240 steps: bit-identical poses");
        t->destroy(a);
        t->destroy(b);
    }
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("physics_conformance_test: EnginePhysicsProviderV1 (WO-074)\n");
    jobs::init();
    run(enginePhysicsNullProvider());
    run(enginePhysicsJoltProvider());
    jobs::shutdown();
    std::printf(g_failures ? "\nFAILED: %d\n" : "\nall passed\n", g_failures);
    return g_failures ? 1 : 0;
}
