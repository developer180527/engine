// ── jolt_provider — Jolt behind EnginePhysicsProviderV1 (DR-0038) ───────────
// Jolt and nothing of the engine's: the header, the standard library, Jolt,
// and Jolt's job adapter over the host's pool. Memory, jobs and the log come
// through EnginePhysicsHostServices. The engine's physics plugin keeps the sync
// with the world (which entities have bodies, refusing parented ones, writing
// poses back as marked writes, CollisionEvents); this file only simulates.
//
// The simulation is JoltPlugin's, moved, with its measurements kept:
//   * capacity grows with content (WO-050): nothing is allocated until the
//     first body, and growth is a rebuild at a larger tier, bodies re-added in
//     creation order with their sleep state, characters re-created, contacts
//     carried across so none is reported twice;
//   * one mutex for the contact queue, kept on purpose (WO-049, DR-0010);
//   * a kinematic target is reached with a real velocity (BUG-0058), and kept,
//     so a body that has arrived stays put;
//   * a character's capsule turns only about its up axis (BUG-0059).
#include <engine/engine_physics_provider.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstddef>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <set>
#include <unordered_map>
#include <utility>
#include <vector>

#include <Jolt/Jolt.h>
#ifndef JPH_CROSS_PLATFORM_DETERMINISTIC
#error "Jolt is built without CROSS_PLATFORM_DETERMINISTIC: the simulation would differ by CPU (DR-0047)"
#endif
#include <Jolt/RegisterTypes.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/JobSystemSingleThreaded.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/ShapeFilter.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/NarrowPhaseQuery.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>

#include "physics/jolt_capacity.h"       // the tiers, shared with JoltPlugin
#include "physics/jolt_jobs_adapter.h"   // Jolt's JobSystem over the host's pool

namespace {

// ── Jolt's process-wide state: allocator hooks, the factory, the types ──────
// Jolt keeps these as globals, so the first instance sets them up and the last
// takes them down. The allocator hooks point at the first instance's host
// services, which the header says outlive it; a later instance with different
// services shares the first's (one engine, one host).
std::mutex g_joltMutex;
int g_joltUsers = 0;
bool g_joltOwnsFactory = false;
EnginePhysicsHostServices g_host{};

void* joltAlloc(size_t n) { return g_host.alloc(g_host.userData, n, 16); }
// 16 on realloc too: Jolt's contract is 16-byte alignment, and it grows arrays
// of 16-byte types with Reallocate (WO-038: at 8 those crashed in SSE code).
void* joltRealloc(void* p, size_t, size_t n) { return g_host.realloc(g_host.userData, p, n, 16); }
void joltFree(void* p) { g_host.free(g_host.userData, p); }
void* joltAlignedAlloc(size_t n, size_t a) { return g_host.alloc(g_host.userData, n, a); }
void joltAlignedFree(void* p) { g_host.free(g_host.userData, p); }

bool joltAcquire(const EnginePhysicsHostServices& host) {
    std::lock_guard lock(g_joltMutex);
    if (g_joltUsers++ > 0) return true;
    // Another owner (the engine's in-process JoltPlugin, until it moves onto
    // this provider) may have set Jolt up already; then it keeps it.
    if (JPH::Factory::sInstance) { g_joltOwnsFactory = false; return true; }
    g_host = host;
    JPH::Allocate = joltAlloc;
    JPH::Reallocate = joltRealloc;
    JPH::Free = joltFree;
    JPH::AlignedAllocate = joltAlignedAlloc;
    JPH::AlignedFree = joltAlignedFree;
    JPH::Factory::sInstance = new JPH::Factory();
    JPH::RegisterTypes();
    g_joltOwnsFactory = true;
    return true;
}
void joltRelease() {
    std::lock_guard lock(g_joltMutex);
    if (--g_joltUsers > 0 || !g_joltOwnsFactory) return;
    JPH::UnregisterTypes();
    delete JPH::Factory::sInstance;
    JPH::Factory::sInstance = nullptr;
    g_joltOwnsFactory = false;
}

// ── Layers ──────────────────────────────────────────────────────────────────
namespace Layers { constexpr JPH::ObjectLayer STATIC = 0, DYNAMIC = 1, COUNT = 2; }
namespace BPLayers {
constexpr JPH::BroadPhaseLayer STATIC(0), DYNAMIC(1);
constexpr JPH::uint COUNT = 2;
}
class BPLayerInterface final : public JPH::BroadPhaseLayerInterface {
public:
    BPLayerInterface() { m_map[Layers::STATIC] = BPLayers::STATIC; m_map[Layers::DYNAMIC] = BPLayers::DYNAMIC; }
    JPH::uint GetNumBroadPhaseLayers() const override { return BPLayers::COUNT; }
    JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer l) const override { return m_map[l]; }
#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
    const char* GetBroadPhaseLayerName(JPH::BroadPhaseLayer l) const override {
        return l == BPLayers::STATIC ? "STATIC" : "DYNAMIC";
    }
#endif
private:
    JPH::BroadPhaseLayer m_map[Layers::COUNT];
};
class ObjVsBP final : public JPH::ObjectVsBroadPhaseLayerFilter {
public:
    bool ShouldCollide(JPH::ObjectLayer o, JPH::BroadPhaseLayer bp) const override {
        return o == Layers::STATIC ? bp == BPLayers::DYNAMIC : true;
    }
};
class ObjPair final : public JPH::ObjectLayerPairFilter {
public:
    bool ShouldCollide(JPH::ObjectLayer a, JPH::ObjectLayer b) const override {
        return !(a == Layers::STATIC && b == Layers::STATIC);
    }
};

struct BodyIDHash {
    size_t operator()(const JPH::BodyID& id) const { return std::hash<JPH::uint32>()(id.GetIndexAndSequenceNumber()); }
};

template <class T> T* rowAt(void* base, uint32_t i, uint32_t stride) {
    return reinterpret_cast<T*>(static_cast<unsigned char*>(base) + (size_t)i * stride);
}
template <class T> const T* rowAt(const void* base, uint32_t i, uint32_t stride) {
    return reinterpret_cast<const T*>(static_cast<const unsigned char*>(base) + (size_t)i * stride);
}
template <class T> T readStruct(const T* in) {
    T out;
    std::memset(&out, 0, sizeof out);
    std::memcpy(&out, in, in->structSize < sizeof(T) ? in->structSize : sizeof(T));
    return out;
}

// The turn of q about `axis` (swing-twist), or false for a rotation of 180
// degrees about an axis perpendicular to it, where none is defined (BUG-0059).
bool twistAbout(JPH::QuatArg q, JPH::Vec3Arg axis, JPH::Quat& out) {
    const JPH::Vec3 p = axis * q.GetXYZ().Dot(axis);
    const JPH::Vec4 t(p.GetX(), p.GetY(), p.GetZ(), q.GetW());
    const float len = t.Length();
    if (len < 1e-6f) return false;
    out = JPH::Quat(t / len);
    return true;
}

// ── The world ───────────────────────────────────────────────────────────────
class JoltWorld {
public:
    // Capacity grows with content: physics/jolt_capacity.h (WO-050).
    using Capacity = jolt_capacity::Capacity;

    EnginePhysicsHostServices host{};
    JPH::Vec3 gravity{0, -9.81f, 0};
    uint32_t hintBodies = 0, hintMovable = 0;   // EnginePhysicsDesc's, used by the first system
    bool stepped = false;                       // the broad phase is optimised once, at the first step

    explicit JoltWorld(const EnginePhysicsHostServices& h) : host(h) {}
    ~JoltWorld() { shutdown(); }

    void log(uint32_t level, const char* fmt, ...) {
        char buf[512];
        va_list ap;
        va_start(ap, fmt);
        std::vsnprintf(buf, sizeof buf, fmt, ap);
        va_end(ap);
        host.log(host.userData, level, buf);
    }

    uint32_t plannedMovable() const { return jolt_capacity::plannedMovableFor(cap); }

    // ── Bodies ─────────────────────────────────────────────────────────────
    struct Body {
        JPH::BodyID id;
        uint64_t userId = 0;
        uint32_t motion = 0;
        bool sensor = false;               // ENGINE_PHYSICS_BODY_F_SENSOR
        bool hasTarget = false;            // a kinematic target, kept until changed
        JPH::RVec3 targetPos;
        JPH::Quat targetRot = JPH::Quat::sIdentity();
    };
    // Ordered by handle, which is creation order: a rebuild re-adds bodies in
    // this order, and Jolt asks for a consistent add/remove order because
    // BodyID recycling feeds its contact sort.
    std::map<EnginePhysicsBodyId, Body> bodies;
    std::unordered_map<JPH::BodyID, EnginePhysicsBodyId, BodyIDHash> byJoltId;   // lookup only
    EnginePhysicsBodyId nextBody = 1;
    uint32_t movable = 0;                  // dynamic + kinematic bodies

    // ── Characters ─────────────────────────────────────────────────────────
    struct Character {
        JPH::Ref<JPH::CharacterVirtual> ch;
        JPH::Ref<JPH::CharacterVirtualSettings> settings;   // for a rebuild
        uint64_t userId = 0;
        JPH::Vec3 desiredHoriz = JPH::Vec3::sZero();
        float vertVel = 0.0f;
        bool grounded = false;
        float gravityScale = 1.0f;
        float stepHeight = 0.3f;
        // Its last update moved it nowhere, standing still on still ground:
        // the next is skipped while nothing changes (stepCharacters).
        bool resting = false;
    };
    std::map<EnginePhysicsCharacterId, Character> characters;   // stepped in creation order
    EnginePhysicsCharacterId nextCharacter = 1;

    // ── The system ─────────────────────────────────────────────────────────
    Capacity cap;
    uint32_t rebuilds = 0;
    uint64_t overflowSteps = 0;
    JPH::EPhysicsUpdateError reported = JPH::EPhysicsUpdateError::None;
    std::unique_ptr<JPH::TempAllocator> temp;
    std::unique_ptr<JoltJobsAdapter> jobs;
    // A small world steps on this thread alone. The Last Rotor's town (about
    // twenty bodies) on the pool: its workers ran 4 ms a second of Jolt and
    // spent ten times that waking and looking for the next of Jolt's many
    // small jobs, 27 % of the game's CPU while playing (Instruments,
    // 2026-12-06). Below kPoolBodies awake there is too little to split.
    static constexpr JPH::uint kPoolBodies = 64;
    std::unique_ptr<JPH::JobSystemSingleThreaded> inlineJobs;
    std::unique_ptr<JPH::PhysicsSystem> physics;
    BPLayerInterface bpInterface;
    ObjVsBP objVsBP;
    ObjPair objPair;

    // ── Contacts ───────────────────────────────────────────────────────────
    // Jolt reports them from its workers, under one mutex (WO-049: persisting
    // contacts take no lock; settled scenes measured 0 samples waiting here).
    // Kept as handles, which survive a rebuild.
    // A begin carries where and how hard (WO-052); an end carries nothing.
    struct Pending { EnginePhysicsBodyId a, b; bool enter; float point[3], normal[3], speed; };
    static_assert(offsetof(Pending, speed) == offsetof(Pending, point) + 6 * sizeof(float),
                  "the sort compares point, normal and speed as one run of bytes");
    std::mutex contactMutex;
    std::vector<Pending> pending;
    // Pairs in contact as reported, by handle (min, max). A rebuilt world
    // re-reports every contact as new on its first step: the flush after a
    // rebuild drops the re-report of a pair already touching, and reports the
    // end of one that did not come back.
    std::set<std::pair<EnginePhysicsBodyId, EnginePhysicsBodyId>> touching, touchingAtRebuild;
    bool suppressReadds = false;
    uint32_t stepsSinceRebuild = 0;
    std::vector<EnginePhysicsContact> contactsOut;   // resolved, waiting for readContacts
    size_t contactsRead = 0;

    // ── Sensors (WO-126) ───────────────────────────────────────────────────
    // Each sensor's overlaps, sorted: a body by its handle, a character by its
    // handle with kCharacterKey set. Handles survive a rebuild, so these do.
    // Jolt's own sensor contacts would miss a sleeping body and every
    // character (its inner body is kinematic and moved without waking), so
    // each sensor asks the world what overlaps it after a step that could
    // have moved something.
    static constexpr uint64_t kCharacterKey = 1ull << 63;
    std::map<EnginePhysicsBodyId, std::vector<uint64_t>> sensors;   // in handle order
    std::vector<JPH::BodyID> m_sensorHits;
    std::vector<uint64_t> m_sensorNow;
    bool charactersRan = false;   // a character ran its update in this step

    // Dynamic bodies whose pose may have changed since the last readBodies.
    // Tracked only once a moved-only read has been asked for: a caller that
    // reads with READ_ALL (the engine does) pays nothing for it. The first
    // moved-only read returns every dynamic body, which "may have moved".
    bool trackMoved = false;
    std::set<EnginePhysicsBodyId> moved;
    // Kinematic bodies with a target, in handle order: a step drives these,
    // not a walk over every body.
    std::set<EnginePhysicsBodyId> targeted;
    std::vector<EnginePhysicsBodyId> movedPage;      // the pass being paged out
    size_t movedPageAt = 0;
    EnginePhysicsBodyId allCursor = 0;
    EnginePhysicsBodyId boundsCursor = 0;
    EnginePhysicsCharacterId charCursor = 0;

    struct Listener final : public JPH::ContactListener {
        JoltWorld* owner = nullptr;
        JPH::ValidateResult OnContactValidate(const JPH::Body&, const JPH::Body&, JPH::RVec3Arg,
                                              const JPH::CollideShapeResult&) override {
            return JPH::ValidateResult::AcceptAllContactsForThisBodyPair;
        }
        void OnContactAdded(const JPH::Body& b1, const JPH::Body& b2, const JPH::ContactManifold& m,
                            JPH::ContactSettings&) override {
            // Before the solver: the velocities are the ones they met with.
            // The point is the middle of the manifold, between the surfaces;
            // Jolt's normal already points from body 1 towards body 2.
            // A character's inner body is not one of ours (user data 0): a
            // character reports no contacts, as before it had one.
            // A sensor's overlaps are found by stepSensors, which sees sleeping
            // bodies and characters too: Jolt's own sensor contacts do not.
            if (!b1.GetUserData() || !b2.GetUserData() || b1.IsSensor() || b2.IsSensor()) return;
            Pending p{b1.GetUserData(), b2.GetUserData(), true, {}, {}, 0.0f};
            JPH::Vec3 mid = JPH::Vec3::sZero();
            const JPH::uint n = m.mRelativeContactPointsOn1.size();
            for (JPH::uint i = 0; i < n; ++i)
                mid += 0.5f * (m.mRelativeContactPointsOn1[i] + m.mRelativeContactPointsOn2[i]);
            const JPH::RVec3 at = m.mBaseOffset + (n ? mid / (float)n : JPH::Vec3::sZero());
            const JPH::Vec3 nrm = m.mWorldSpaceNormal.NormalizedOr(JPH::Vec3::sZero());
            const float closing = (b1.GetPointVelocity(at) - b2.GetPointVelocity(at)).Dot(nrm);
            p.point[0] = (float)at.GetX(); p.point[1] = (float)at.GetY(); p.point[2] = (float)at.GetZ();
            p.normal[0] = nrm.GetX(); p.normal[1] = nrm.GetY(); p.normal[2] = nrm.GetZ();
            p.speed = closing > 0.0f ? closing : 0.0f;
            std::lock_guard lock(owner->contactMutex);
            owner->pending.push_back(p);
        }
        void OnContactPersisted(const JPH::Body&, const JPH::Body&, const JPH::ContactManifold&,
                                JPH::ContactSettings&) override {}
        void OnContactRemoved(const JPH::SubShapeIDPair& pair) override {
            // Only ids here. The map is not written during a step, so reading
            // it from the workers is safe.
            auto a = owner->byJoltId.find(pair.GetBody1ID()), b = owner->byJoltId.find(pair.GetBody2ID());
            if (a == owner->byJoltId.end() || b == owner->byJoltId.end()) return;
            if (owner->sensors.count(a->second) || owner->sensors.count(b->second)) return;
            std::lock_guard lock(owner->contactMutex);
            owner->pending.push_back({a->second, b->second, false, {}, {}, 0.0f});
        }
    } listener;

    void createSystem(Capacity c) {
        cap = c;
        temp = std::make_unique<JPH::TempAllocatorImplWithMallocFallback>(
            std::max(jolt_capacity::kMinTempBytes, c.constraints * jolt_capacity::kTempBytesPerConstraint));
        if (!jobs) jobs = std::make_unique<JoltJobsAdapter>(JPH::cMaxPhysicsJobs, JPH::cMaxPhysicsBarriers, &host);
        if (!inlineJobs) inlineJobs = std::make_unique<JPH::JobSystemSingleThreaded>(JPH::cMaxPhysicsJobs);
        physics = std::make_unique<JPH::PhysicsSystem>();
        physics->Init(c.bodies, 0, c.pairs, c.constraints, bpInterface, objVsBP, objPair);
        physics->SetGravity(gravity);
        listener.owner = this;
        physics->SetContactListener(&listener);
    }

    // The world exists and fits `n` bodies, `mov` of them movable.
    void ensureWorld(uint32_t n, uint32_t mov) {
        using namespace jolt_capacity;
        if (!physics) {
            // The first system is sized for what the engine said is coming, so
            // a scene's spawn at Play does not rebuild once per tier.
            createSystem(capacityFor(std::max(n, hintBodies), std::max(mov, hintMovable)));
            return;
        }
        const bool needBodies = n > cap.bodies && cap.bodies < kBodyCeiling;
        const bool needContact = mov > plannedMovable() && cap.constraints < kConstraintCeiling;
        if (!needBodies && !needContact) return;
        const Capacity want = capacityFor(n, mov);
        Capacity c;
        c.bodies = std::max(cap.bodies, want.bodies);
        c.pairs = std::max(cap.pairs, want.pairs);
        c.constraints = std::max(cap.constraints, want.constraints);
        rebuild(c, needBodies ? "bodies" : "movable bodies");
    }

    // Jolt cannot grow a PhysicsSystem: snapshot, rebuild larger, re-add.
    void rebuild(Capacity c, const char* why) {
        if (jobs && !jobs->drain()) { log(2, "cannot grow the physics world: jobs did not drain"); return; }
        struct Snap { EnginePhysicsBodyId h; JPH::BodyCreationSettings s; bool active; };
        std::vector<Snap> snaps;
        snaps.reserve(bodies.size());
        for (auto& [h, b] : bodies) {
            JPH::BodyLockRead l(physics->GetBodyLockInterface(), b.id);
            if (l.Succeeded()) snaps.push_back({h, l.GetBody().GetBodyCreationSettings(), l.GetBody().IsActive()});
        }
        struct CSnap { EnginePhysicsCharacterId h; JPH::RVec3 p; JPH::Quat r; JPH::Vec3 v; };
        std::vector<CSnap> cs;
        for (auto& [h, c2] : characters) cs.push_back({h, c2.ch->GetPosition(), c2.ch->GetRotation(), c2.ch->GetLinearVelocity()});
        for (auto& [h, c2] : characters) c2.ch = nullptr;   // they hold the old system
        byJoltId.clear();
        physics.reset();
        const Capacity old = cap;
        createSystem(c);
        auto& bi = physics->GetBodyInterface();
        for (const Snap& s : snaps) {
            // SLEEP STATE IS PRESERVED: in this Jolt a body going to sleep
            // reports its contacts as ended, so waking a sleeping pile here
            // would report them all as new.
            const JPH::BodyID id = bi.CreateAndAddBody(s.s, s.active ? JPH::EActivation::Activate
                                                                     : JPH::EActivation::DontActivate);
            Body& b = bodies[s.h];
            b.id = id;
            if (!id.IsInvalid()) byJoltId[id] = s.h;
        }
        physics->OptimizeBroadPhase();
        for (const CSnap& s : cs) {
            Character& c2 = characters[s.h];
            c2.ch = new JPH::CharacterVirtual(c2.settings.GetPtr(), s.p, s.r, physics.get());
            c2.ch->SetLinearVelocity(s.v);
        }
        wakeCharacters();   // new characters: no floor found yet
        touchingAtRebuild = touching;
        suppressReadds = true;
        stepsSinceRebuild = 0;
        ++rebuilds;
        log(0, "world grown (%s): bodies %u->%u, pairs %u->%u, constraints %u->%u (%zu bodies, %zu characters re-added)",
            why, old.bodies, c.bodies, old.pairs, c.pairs, old.constraints, c.constraints, snaps.size(), cs.size());
    }

    void growForOverflow(JPH::EPhysicsUpdateError err) {
        using namespace jolt_capacity;
        Capacity c = cap;
        if ((uint32_t)err & (uint32_t)JPH::EPhysicsUpdateError::BodyPairCacheFull) c.pairs = std::min(kPairCeiling, c.pairs * 4);
        if ((uint32_t)err & ((uint32_t)JPH::EPhysicsUpdateError::ManifoldCacheFull |
                             (uint32_t)JPH::EPhysicsUpdateError::ContactConstraintsFull))
            c.constraints = std::min(kConstraintCeiling, c.constraints * 4);
        if (c.pairs != cap.pairs || c.constraints != cap.constraints) rebuild(c, "contacts");
    }

    void reportUpdateErrors(JPH::EPhysicsUpdateError err) {
        if (err == JPH::EPhysicsUpdateError::None) return;
        ++overflowSteps;
        struct Kind { JPH::EPhysicsUpdateError bit; const char* what; };
        static const Kind kKinds[] = {
            {JPH::EPhysicsUpdateError::ManifoldCacheFull, "manifold cache full: too many contacts"},
            {JPH::EPhysicsUpdateError::BodyPairCacheFull, "body pair cache full: too many touching bodies"},
            {JPH::EPhysicsUpdateError::ContactConstraintsFull, "contact constraint buffer full"},
        };
        for (const Kind& k : kKinds)
            if (((uint32_t)err & (uint32_t)k.bit) && !((uint32_t)reported & (uint32_t)k.bit)) {
                reported = reported | k.bit;
                log(2, "%s; this step's contacts beyond it were DROPPED. The world grows for the next step "
                       "(WO-050) unless it is at its ceiling (%zu bodies)", k.what, bodies.size());
            }
    }

    void shutdown() {
        if (!physics && !jobs) return;
        // Drain first, while everything the jobs touch is alive. On a stall the
        // adapter is leaked rather than freed under a running job: Stop in the
        // editor must not take the user's scene with it (see JoltJobsAdapter).
        if (jobs && !jobs->drain()) {
            log(2, "physics jobs did not finish in 30s: leaking the job adapter rather than freeing it under "
                   "them. The pool is stuck and the process is already in undefined behaviour; save your work.");
            (void)jobs.release();
        }
        if (physics) {
            auto& bi = physics->GetBodyInterface();
            for (auto& [h, b] : bodies)
                if (!b.id.IsInvalid()) { bi.RemoveBody(b.id); bi.DestroyBody(b.id); }
        }
        bodies.clear();
        byJoltId.clear();
        sensors.clear();
        characters.clear();
        physics.reset();
        jobs.reset();
        temp.reset();
    }

    // ── Steps ──────────────────────────────────────────────────────────────
    void collectActive(JPH::BodyIDVector& scratch) {
        if (!trackMoved) return;
        scratch.clear();
        physics->GetActiveBodies(JPH::EBodyType::RigidBody, scratch);
        for (const JPH::BodyID& id : scratch) {
            auto it = byJoltId.find(id);
            if (it == byJoltId.end()) continue;
            auto b = bodies.find(it->second);
            if (b != bodies.end() && b->second.motion == ENGINE_PHYSICS_MOTION_DYNAMIC) moved.insert(it->second);
        }
    }

    void step(float dt) {
        if (!physics) return;   // no content: nothing to step
        // Once, after the bodies that exist before the first step: what
        // JoltPlugin did at simulation start, after spawning the scene.
        if (!stepped) { physics->OptimizeBroadPhase(); stepped = true; }
        auto& bi = physics->GetBodyInterface();
        for (EnginePhysicsBodyId h : targeted) {
            const Body& b = bodies.at(h);
            bi.MoveKinematic(b.id, b.targetPos, b.targetRot, dt);
        }
        // A body that goes to sleep in this step moved in it, and is no longer
        // active after it: both ends are collected.
        collectActive(m_active);
        // Nothing awake and the world unedited since the last update: Jolt's
        // update would only build and run its job graph to find no work (40 %
        // of The Last Rotor's physics step with every body asleep,
        // Instruments, 2026-12-07). It still runs once after an edit (a body
        // added, removed or teleported) and once after the last body fell
        // asleep: Jolt reports the contacts that ended with either in the
        // update after.
        const uint32_t awake = physics->GetNumActiveBodies(JPH::EBodyType::RigidBody);
        JPH::EPhysicsUpdateError err = JPH::EPhysicsUpdateError::None;
        const bool updates = awake > 0 || edited || ranAwake;
        if (updates) {
            JPH::JobSystem* js = awake < kPoolBodies
                ? static_cast<JPH::JobSystem*>(inlineJobs.get()) : static_cast<JPH::JobSystem*>(jobs.get());
            err = physics->Update(dt, 1, temp.get(), js);
            edited = false;
            ranAwake = awake > 0;
        }
        collectActive(m_active);
        reportUpdateErrors(err);
        ++stepsSinceRebuild;
        // This step's contacts are resolved BEFORE the world can grow: a
        // rebuild takes `touching` as what the grown world will report again,
        // and a pair that began in the overflowing step must be in it, or the
        // next step reports it beginning a second time.
        resolveContacts();
        if (err != JPH::EPhysicsUpdateError::None) growForOverflow(err);
        stepCharacters(dt);
        // Nothing moved (no update, every character resting): what overlaps
        // each sensor is what did.
        if (updates || charactersRan) stepSensors();
    }

    // Every sensor's overlaps against the last step's, as begins and ends:
    // userA the sensor, userB what entered or left. Sensors in handle order,
    // each one's ends before its begins, each in key order. Whatever left
    // the world (destroyed) ends silently, as a destroyed body's contacts do.
    void stepSensors() {
        if (sensors.empty()) return;
        struct Ignore final : JPH::BodyFilter {
            JPH::BodyID self;
            bool ShouldCollide(const JPH::BodyID& id) const override { return id != self; }
            bool ShouldCollideLocked(const JPH::Body& b) const override { return !b.IsSensor(); }
        } bodyFilter;
        struct Ids final : JPH::CollideShapeCollector {
            std::vector<JPH::BodyID>* out = nullptr;
            void AddHit(const JPH::CollideShapeResult& r) override { out->push_back(r.mBodyID2); }
        } collector;
        collector.out = &m_sensorHits;
        // Only what moves: the static layer's filters pass the dynamic layer,
        // which holds every movable body and each character's inner body.
        const JPH::DefaultBroadPhaseLayerFilter bpFilter = physics->GetDefaultBroadPhaseLayerFilter(Layers::STATIC);
        const JPH::DefaultObjectLayerFilter objFilter = physics->GetDefaultLayerFilter(Layers::STATIC);
        const JPH::ShapeFilter shapeFilter;
        const JPH::CollideShapeSettings settings;
        const JPH::BodyInterface& bi = physics->GetBodyInterfaceNoLock();
        const JPH::NarrowPhaseQuery& query = physics->GetNarrowPhaseQueryNoLock();
        for (auto& [h, inside] : sensors) {
            const Body& b = bodies.at(h);
            const JPH::TransformedShape ts = bi.GetTransformedShape(b.id);
            if (!ts.mShape) continue;
            m_sensorHits.clear();
            collector.Reset();
            bodyFilter.self = b.id;
            query.CollideShape(ts.mShape, ts.GetShapeScale(), ts.GetCenterOfMassTransform(), settings,
                               JPH::RVec3::sZero(), collector, bpFilter, objFilter, bodyFilter, shapeFilter);
            m_sensorNow.clear();
            for (const JPH::BodyID& id : m_sensorHits) {
                if (auto it = byJoltId.find(id); it != byJoltId.end()) { m_sensorNow.push_back(it->second); continue; }
                for (const auto& [ch, c] : characters)
                    if (c.ch && c.ch->GetInnerBodyID() == id) { m_sensorNow.push_back(ch | kCharacterKey); break; }
            }
            std::sort(m_sensorNow.begin(), m_sensorNow.end());
            m_sensorNow.erase(std::unique(m_sensorNow.begin(), m_sensorNow.end()), m_sensorNow.end());
            if (m_sensorNow == inside) continue;
            auto userOf = [&](uint64_t key, uint64_t& user, JPH::RVec3& at) {
                if (key & kCharacterKey) {
                    auto c = characters.find(key & ~kCharacterKey);
                    if (c == characters.end() || !c->second.ch) return false;
                    user = c->second.userId;
                    at = c->second.ch->GetPosition();
                    return true;
                }
                auto o = bodies.find(key);
                if (o == bodies.end()) return false;
                user = o->second.userId;
                at = bi.GetCenterOfMassPosition(o->second.id);
                return true;
            };
            auto emit = [&](uint64_t key, bool began) {
                uint64_t user = 0;
                JPH::RVec3 at = JPH::RVec3::sZero();
                if (!userOf(key, user, at)) return;
                EnginePhysicsContact c{};
                c.userA = b.userId;
                c.userB = user;
                c.began = began ? 1u : 0u;
                if (began) { c.point[0] = (float)at.GetX(); c.point[1] = (float)at.GetY(); c.point[2] = (float)at.GetZ(); }
                contactsOut.push_back(c);
            };
            for (uint64_t k : inside)
                if (!std::binary_search(m_sensorNow.begin(), m_sensorNow.end(), k)) emit(k, false);
            for (uint64_t k : m_sensorNow)
                if (!std::binary_search(inside.begin(), inside.end(), k)) emit(k, true);
            inside.swap(m_sensorNow);
        }
    }

    // The world changed shape: a resting character's floor may be gone, or
    // something may now overlap it. Each runs its next update.
    void wakeCharacters() {
        for (auto& [h, c] : characters) c.resting = false;
        edited = true;
    }
    bool edited = true;     // a body added, removed or teleported since the last update
    bool ranAwake = false;  // the last update had a body awake

    void stepCharacters(float dt) {
        charactersRan = false;
        if (characters.empty()) return;
        const JPH::Vec3 g = physics->GetGravity();
        JPH::DefaultBroadPhaseLayerFilter bpFilter = physics->GetDefaultBroadPhaseLayerFilter(Layers::DYNAMIC);
        JPH::DefaultObjectLayerFilter objFilter = physics->GetDefaultLayerFilter(Layers::DYNAMIC);
        JPH::BodyFilter bodyFilter;
        JPH::ShapeFilter shapeFilter;
        // A character standing still is skipped: its update would find the
        // same floor and move it nowhere (The Last Rotor's idle zombies were
        // 60 % of its physics step, Instruments, 2026-12-06). Only while no
        // dynamic body is awake, since one could roll into it. Another
        // character stops at its inner body and does not push it.
        const JPH::BodyInterface& bi = physics->GetBodyInterfaceNoLock();
        bool dynamicAwake = false;
        m_awake.clear();
        physics->GetActiveBodies(JPH::EBodyType::RigidBody, m_awake);
        for (const JPH::BodyID& id : m_awake)
            if (bi.GetMotionType(id) == JPH::EMotionType::Dynamic) { dynamicAwake = true; break; }
        for (auto& [h, c] : characters) {
            const bool grounded = c.ch->GetGroundState() == JPH::CharacterBase::EGroundState::OnGround;
            if (grounded && c.vertVel < 0.0f) c.vertVel = 0.0f;
            const JPH::BodyID ground = c.ch->GetGroundBodyID();
            const bool still = grounded && c.vertVel == 0.0f && c.desiredHoriz.IsNearZero() && !dynamicAwake &&
                               (ground.IsInvalid() || !bi.IsActive(ground));
            if (still && c.resting) continue;
            charactersRan = true;
            const JPH::RVec3 before = c.ch->GetPosition();
            c.vertVel += g.GetY() * c.gravityScale * dt;
            c.ch->SetLinearVelocity(c.desiredHoriz + JPH::Vec3(0, c.vertVel, 0));
            JPH::CharacterVirtual::ExtendedUpdateSettings up;
            up.mWalkStairsStepUp = JPH::Vec3(0, c.stepHeight, 0);
            c.ch->ExtendedUpdate(dt, g * c.gravityScale, up, bpFilter, objFilter, bodyFilter, shapeFilter, *temp);
            c.grounded = c.ch->GetGroundState() == JPH::CharacterBase::EGroundState::OnGround;
            c.resting = still && c.grounded && (c.ch->GetPosition() - before).LengthSq() < 1e-12f;
        }
    }

    // The contacts Jolt reported, made into begins and ends: sorted (they
    // arrive in thread-arrival order, BUG-0054), each pair's ends before its
    // begins, re-reports after a rebuild dropped.
    void resolveContacts() {
        std::vector<Pending> local;
        { std::lock_guard lock(contactMutex); local.swap(pending); }
        std::sort(local.begin(), local.end(), [](const Pending& x, const Pending& y) {
            const auto xlo = std::min(x.a, x.b), xhi = std::max(x.a, x.b);
            const auto ylo = std::min(y.a, y.b), yhi = std::max(y.a, y.b);
            if (xlo != ylo) return xlo < ylo;
            if (xhi != yhi) return xhi < yhi;
            if (x.enter != y.enter) return x.enter < y.enter;
            if (x.a != y.a) return x.a < y.a;
            // One pair can begin once per sub-shape pair, from different
            // workers: the payload decides, so the order is never the race's.
            return std::memcmp(x.point, y.point, sizeof x.point + sizeof x.normal + sizeof x.speed) < 0;
        });
        std::set<std::pair<EnginePhysicsBodyId, EnginePhysicsBodyId>> readded;
        auto emit = [&](EnginePhysicsBodyId a, EnginePhysicsBodyId b, bool began, const Pending* from = nullptr) {
            auto ia = bodies.find(a), ib = bodies.find(b);
            if (ia == bodies.end() || ib == bodies.end()) return;
            EnginePhysicsContact c{};
            c.userA = ia->second.userId;
            c.userB = ib->second.userId;
            c.began = began ? 1u : 0u;
            if (began && from) {
                std::memcpy(c.point, from->point, sizeof c.point);
                std::memcpy(c.normal, from->normal, sizeof c.normal);
                c.speed = from->speed;
            }
            contactsOut.push_back(c);
        };
        for (const Pending& p : local) {
            if (!bodies.count(p.a) || !bodies.count(p.b)) continue;
            const auto key = std::minmax(p.a, p.b);
            if (p.enter) {
                if (suppressReadds && touchingAtRebuild.count(key) && touching.count(key) && readded.insert(key).second)
                    continue;
                touching.insert(key);
            } else {
                touching.erase(key);
            }
            emit(p.a, p.b, p.enter, &p);
        }
        if (suppressReadds && stepsSinceRebuild > 0) {
            for (const auto& key : touchingAtRebuild) {
                if (readded.count(key) || !touching.count(key)) continue;
                touching.erase(key);
                emit(key.first, key.second, false);
            }
            touchingAtRebuild.clear();
            suppressReadds = false;
        }
    }

    void fillState(EnginePhysicsBodyId h, const Body& b, EnginePhysicsBodyState& s) {
        std::memset(&s, 0, sizeof s);
        s.body = h;
        s.userId = b.userId;
        if (!physics || b.id.IsInvalid()) return;
        auto& bi = physics->GetBodyInterfaceNoLock();
        const JPH::RVec3 p = bi.GetPosition(b.id);
        const JPH::Quat q = bi.GetRotation(b.id);
        const JPH::Vec3 v = bi.GetLinearVelocity(b.id), w = bi.GetAngularVelocity(b.id);
        s.position[0] = (float)p.GetX(); s.position[1] = (float)p.GetY(); s.position[2] = (float)p.GetZ();
        s.rotation[0] = q.GetX(); s.rotation[1] = q.GetY(); s.rotation[2] = q.GetZ(); s.rotation[3] = q.GetW();
        s.linearVelocity[0] = v.GetX(); s.linearVelocity[1] = v.GetY(); s.linearVelocity[2] = v.GetZ();
        s.angularVelocity[0] = w.GetX(); s.angularVelocity[1] = w.GetY(); s.angularVelocity[2] = w.GetZ();
        if (bi.IsActive(b.id)) s.flags |= ENGINE_PHYSICS_STATE_F_ACTIVE;
    }

    JPH::BodyIDVector m_active;   // scratch for collectActive
    JPH::BodyIDVector m_awake;    // scratch for stepCharacters
};

JoltWorld* W(void* p) { return static_cast<JoltWorld*>(p); }

// ── The table's functions ───────────────────────────────────────────────────
EnginePhysicsResult create(const EnginePhysicsDesc* desc, const EnginePhysicsHostServices* host, void** out) {
    if (!desc || !host || !out || !host->alloc || !host->realloc || !host->free || !host->submit ||
        !host->workerCount || !host->log)
        return ENGINE_PHYSICS_E_INVALID;
    const EnginePhysicsHostServices h = readStruct(host);
    const EnginePhysicsDesc d = readStruct(desc);
    joltAcquire(h);
    JoltWorld* w = new (std::nothrow) JoltWorld(h);
    if (!w) { joltRelease(); return ENGINE_PHYSICS_E_OUT_OF_MEMORY; }
    w->gravity = JPH::Vec3(d.gravity[0], d.gravity[1], d.gravity[2]);
    w->hintBodies = d.bodiesHint;
    w->hintMovable = d.movableHint;
    *out = w;
    return ENGINE_PHYSICS_OK;
}

void destroy(void* p) {
    if (!p) return;
    delete W(p);
    joltRelease();
}

EnginePhysicsResult createBody(void* p, const EnginePhysicsBodyDesc* in, EnginePhysicsBodyId* out) {
    if (!p || !in || !out) return ENGINE_PHYSICS_E_INVALID;
    const EnginePhysicsBodyDesc d = readStruct(in);
    if (d.motion > ENGINE_PHYSICS_MOTION_DYNAMIC || d.shape > ENGINE_PHYSICS_SHAPE_CAPSULE) return ENGINE_PHYSICS_E_INVALID;
    JoltWorld* w = W(p);
    JPH::ShapeRefC shape;
    switch (d.shape) {
    case ENGINE_PHYSICS_SHAPE_SPHERE:  shape = JPH::SphereShapeSettings(d.radius).Create().Get(); break;
    case ENGINE_PHYSICS_SHAPE_CAPSULE: shape = JPH::CapsuleShapeSettings(d.halfHeight, d.radius).Create().Get(); break;
    default: {
        // Jolt refuses a box thinner than its convex radius: a plane fitted to
        // its mesh is one (WO-124), so the radius shrinks to fit.
        const float thinnest = std::min({d.halfExtent[0], d.halfExtent[1], d.halfExtent[2]});
        shape = JPH::BoxShapeSettings(JPH::Vec3(d.halfExtent[0], d.halfExtent[1], d.halfExtent[2]),
                                      std::min(JPH::cDefaultConvexRadius, std::max(0.0f, thinnest)))
                    .Create().Get();
        break;
    }
    }
    if (!shape) return ENGINE_PHYSICS_E_INVALID;
    // The shape's middle off the body's origin (a mesh with its pivot at its
    // feet): the body's pose is still the origin, so write-back is unchanged.
    if (d.center[0] != 0.0f || d.center[1] != 0.0f || d.center[2] != 0.0f) {
        shape = JPH::RotatedTranslatedShapeSettings(JPH::Vec3(d.center[0], d.center[1], d.center[2]),
                                                    JPH::Quat::sIdentity(), shape).Create().Get();
        if (!shape) return ENGINE_PHYSICS_E_INVALID;
    }
    JPH::EMotionType motion = JPH::EMotionType::Dynamic;
    JPH::ObjectLayer layer = Layers::DYNAMIC;
    if (d.motion == ENGINE_PHYSICS_MOTION_STATIC) { motion = JPH::EMotionType::Static; layer = Layers::STATIC; }
    else if (d.motion == ENGINE_PHYSICS_MOTION_KINEMATIC) motion = JPH::EMotionType::Kinematic;
    JPH::BodyCreationSettings s(shape, JPH::RVec3(d.position[0], d.position[1], d.position[2]),
                                JPH::Quat(d.rotation[0], d.rotation[1], d.rotation[2], d.rotation[3]).Normalized(),
                                motion, layer);
    s.mRestitution = d.restitution;
    s.mFriction = d.friction;
    // Nothing collides with it; stepSensors reports what overlaps it.
    const bool sensor = (d.flags & ENGINE_PHYSICS_BODY_F_SENSOR) != 0;
    s.mIsSensor = sensor;
    s.mGravityFactor = motion == JPH::EMotionType::Dynamic ? d.gravityFactor : 0.0f;
    if (motion == JPH::EMotionType::Dynamic) {
        s.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
        s.mMassPropertiesOverride.mMass = d.mass > 0 ? d.mass : 1.0f;
    }
    const EnginePhysicsBodyId h = w->nextBody++;
    s.mUserData = h;   // the contact listener's way back to the handle
    const bool isMovable = motion != JPH::EMotionType::Static;
    w->ensureWorld((uint32_t)(w->bodies.size() + w->characters.size()) + 1, w->movable + (uint32_t)w->characters.size() + (isMovable ? 1u : 0u));
    if (!w->physics) return ENGINE_PHYSICS_E_OUT_OF_MEMORY;
    const bool asleep = motion == JPH::EMotionType::Static || (d.flags & ENGINE_PHYSICS_BODY_F_START_ASLEEP);
    const JPH::BodyID id = w->physics->GetBodyInterface().CreateAndAddBody(
        s, asleep ? JPH::EActivation::DontActivate : JPH::EActivation::Activate);
    if (id.IsInvalid()) return ENGINE_PHYSICS_E_FULL;
    JoltWorld::Body& b = w->bodies[h];
    b.id = id;
    b.userId = d.userId;
    b.motion = d.motion;
    b.sensor = sensor;
    if (sensor) w->sensors[h];   // overlapping nothing until its first step
    w->byJoltId[id] = h;
    if (isMovable) ++w->movable;
    w->wakeCharacters();
    *out = h;
    return ENGINE_PHYSICS_OK;
}

EnginePhysicsResult destroyBody(void* p, EnginePhysicsBodyId h) {
    JoltWorld* w = W(p);
    if (!w) return ENGINE_PHYSICS_E_INVALID;
    auto it = w->bodies.find(h);
    if (it == w->bodies.end()) return ENGINE_PHYSICS_E_NOT_FOUND;
    auto& bi = w->physics->GetBodyInterface();
    if (it->second.motion != ENGINE_PHYSICS_MOTION_STATIC && w->movable) --w->movable;
    w->byJoltId.erase(it->second.id);
    bi.RemoveBody(it->second.id);
    bi.DestroyBody(it->second.id);
    w->wakeCharacters();
    w->moved.erase(h);
    w->targeted.erase(h);
    w->sensors.erase(h);   // a destroyed sensor's overlaps end silently, as its contacts do
    w->bodies.erase(it);
    return ENGINE_PHYSICS_OK;
}

EnginePhysicsResult writeBodies(void* p, const EnginePhysicsBodyWrite* rows, uint32_t count, uint32_t stride) {
    JoltWorld* w = W(p);
    if (!w || (count && (!rows || stride < sizeof(EnginePhysicsBodyWrite)))) return ENGINE_PHYSICS_E_INVALID;
    EnginePhysicsResult r = ENGINE_PHYSICS_OK;
    for (uint32_t i = 0; i < count; ++i) {
        const EnginePhysicsBodyWrite& wr = *rowAt<EnginePhysicsBodyWrite>(rows, i, stride);
        auto it = w->bodies.find(wr.body);
        if (it == w->bodies.end()) { r = ENGINE_PHYSICS_E_NOT_FOUND; continue; }
        JoltWorld::Body& b = it->second;
        auto& bi = w->physics->GetBodyInterface();
        const JPH::RVec3 pos(wr.position[0], wr.position[1], wr.position[2]);
        const JPH::Quat rot = JPH::Quat(wr.rotation[0], wr.rotation[1], wr.rotation[2], wr.rotation[3]).Normalized();
        const JPH::Vec3 v(wr.vector[0], wr.vector[1], wr.vector[2]);
        switch (wr.op) {
        case ENGINE_PHYSICS_WRITE_MOVE_KINEMATIC:
            if (b.motion != ENGINE_PHYSICS_MOTION_KINEMATIC) break;
            b.hasTarget = true;
            w->targeted.insert(wr.body);
            b.targetPos = pos;
            b.targetRot = rot;
            break;
        case ENGINE_PHYSICS_WRITE_SET_VELOCITY:
            // A static body has no velocity, and a kinematic one's comes from
            // its target: only a dynamic body takes one (the null provider too).
            if (b.motion != ENGINE_PHYSICS_MOTION_DYNAMIC) break;
            bi.ActivateBody(b.id);
            bi.SetLinearVelocity(b.id, v);
            break;
        case ENGINE_PHYSICS_WRITE_ADD_IMPULSE:
            if (b.motion != ENGINE_PHYSICS_MOTION_DYNAMIC) break;
            bi.ActivateBody(b.id);
            bi.AddImpulse(b.id, v);
            break;
        case ENGINE_PHYSICS_WRITE_TELEPORT:
            // SetPositionAndRotation, not MoveKinematic: a teleport implies no
            // velocity. A kinematic body's kept target moves with it.
            bi.SetPositionAndRotation(b.id, pos, rot, b.motion == ENGINE_PHYSICS_MOTION_STATIC
                                                          ? JPH::EActivation::DontActivate
                                                          : JPH::EActivation::Activate);
            w->wakeCharacters();
            if (b.motion != ENGINE_PHYSICS_MOTION_STATIC) {
                bi.SetLinearVelocity(b.id, JPH::Vec3::sZero());
                bi.SetAngularVelocity(b.id, JPH::Vec3::sZero());
            }
            if (b.hasTarget) { b.targetPos = pos; b.targetRot = rot; }
            if (w->trackMoved && b.motion == ENGINE_PHYSICS_MOTION_DYNAMIC) w->moved.insert(wr.body);
            break;
        default:
            r = ENGINE_PHYSICS_E_INVALID;
        }
    }
    return r;
}

EnginePhysicsResult step(void* p, float dt) {
    if (!p || !(dt > 0)) return ENGINE_PHYSICS_E_INVALID;
    W(p)->step(dt);
    return ENGINE_PHYSICS_OK;
}

uint32_t readBodies(void* p, uint32_t flags, EnginePhysicsBodyState* out, uint32_t max, uint32_t stride) {
    JoltWorld* w = W(p);
    if (!w || !out || stride < sizeof(EnginePhysicsBodyState)) return 0;
    uint32_t n = 0;
    if (flags & ENGINE_PHYSICS_READ_ALL) {
        for (auto it = w->bodies.upper_bound(w->allCursor); it != w->bodies.end() && n < max; ++it) {
            if (it->second.motion != ENGINE_PHYSICS_MOTION_DYNAMIC) continue;
            w->fillState(it->first, it->second, *rowAt<EnginePhysicsBodyState>(out, n++, stride));
            w->allCursor = it->first;
        }
        if (n < max) w->allCursor = 0;
        return n;
    }
    // A pass over what moved, paged: taken whole at its first page, so bodies
    // that move between pages wait for the next pass.
    if (!w->trackMoved) {
        w->trackMoved = true;
        for (const auto& [h, b] : w->bodies)
            if (b.motion == ENGINE_PHYSICS_MOTION_DYNAMIC) w->moved.insert(h);
    }
    if (w->movedPageAt == 0 && w->movedPage.empty()) {
        w->movedPage.assign(w->moved.begin(), w->moved.end());
        w->moved.clear();
    }
    while (w->movedPageAt < w->movedPage.size() && n < max) {
        const EnginePhysicsBodyId h = w->movedPage[w->movedPageAt++];
        auto it = w->bodies.find(h);
        if (it != w->bodies.end()) w->fillState(h, it->second, *rowAt<EnginePhysicsBodyState>(out, n++, stride));
    }
    if (n < max) { w->movedPage.clear(); w->movedPageAt = 0; }
    return n;
}

uint32_t readContacts(void* p, EnginePhysicsContact* out, uint32_t max, uint32_t stride) {
    JoltWorld* w = W(p);
    if (!w || !out || stride < ENGINE_PHYSICS_CONTACT_SIZE_V1) return 0;
    // A reader of the first, shorter row gets that much of each (WO-052).
    const size_t bytes = std::min<size_t>(stride, sizeof(EnginePhysicsContact));
    uint32_t n = 0;
    while (w->contactsRead < w->contactsOut.size() && n < max)
        std::memcpy(rowAt<EnginePhysicsContact>(out, n++, stride), &w->contactsOut[w->contactsRead++], bytes);
    if (n < max) { w->contactsOut.clear(); w->contactsRead = 0; }
    return n;
}

EnginePhysicsResult getBodyState(void* p, const EnginePhysicsBodyId* ids, uint32_t count,
                                 EnginePhysicsBodyState* out, uint32_t stride) {
    JoltWorld* w = W(p);
    if (!w || (count && (!ids || !out || stride < sizeof(EnginePhysicsBodyState)))) return ENGINE_PHYSICS_E_INVALID;
    for (uint32_t i = 0; i < count; ++i) {
        EnginePhysicsBodyState& s = *rowAt<EnginePhysicsBodyState>(out, i, stride);
        auto it = w->bodies.find(ids[i]);
        if (it == w->bodies.end()) std::memset(&s, 0, sizeof s);
        else w->fillState(it->first, it->second, s);
    }
    return ENGINE_PHYSICS_OK;
}

EnginePhysicsResult raycast(void* p, const EnginePhysicsRay* rays, uint32_t count, uint32_t rayStride,
                            EnginePhysicsRayHit* hits, uint32_t hitStride) {
    JoltWorld* w = W(p);
    if (!w || (count && (!rays || !hits || rayStride < sizeof(EnginePhysicsRay) || hitStride < sizeof(EnginePhysicsRayHit))))
        return ENGINE_PHYSICS_E_INVALID;
    for (uint32_t i = 0; i < count; ++i) {
        const EnginePhysicsRay& r = *rowAt<EnginePhysicsRay>(rays, i, rayStride);
        EnginePhysicsRayHit& out = *rowAt<EnginePhysicsRayHit>(hits, i, hitStride);
        std::memset(&out, 0, sizeof out);
        if (!w->physics) continue;
        JPH::Vec3 dir(r.direction[0], r.direction[1], r.direction[2]);
        const float len = dir.Length();
        if (len < 1e-6f || !(r.maxDistance > 0)) continue;
        dir = dir / len;
        const JPH::RRayCast ray(JPH::RVec3(r.origin[0], r.origin[1], r.origin[2]), dir * r.maxDistance);
        JPH::RayCastResult res;
        // A ray passes through a sensor: a trigger volume is not a surface.
        struct NotSensor final : JPH::BodyFilter {
            bool ShouldCollideLocked(const JPH::Body& b) const override { return !b.IsSensor(); }
        } notSensor;
        if (!w->physics->GetNarrowPhaseQuery().CastRay(ray, res, {}, {}, notSensor)) continue;
        const JPH::RVec3 pt = ray.GetPointOnRay(res.mFraction);
        if (auto h = w->byJoltId.find(res.mBodyID); h != w->byJoltId.end()) {
            out.body = h->second;
            out.userId = w->bodies[h->second].userId;
        } else {
            // A character's inner body: the capsule a ray stops at. Few
            // characters, and only a hit on one looks.
            for (const auto& [ch, c] : w->characters)
                if (c.ch && c.ch->GetInnerBodyID() == res.mBodyID) { out.character = ch; out.userId = c.userId; break; }
            if (!out.character) continue;
        }
        out.distance = res.mFraction * r.maxDistance;
        out.point[0] = (float)pt.GetX(); out.point[1] = (float)pt.GetY(); out.point[2] = (float)pt.GetZ();
        JPH::BodyLockRead lock(w->physics->GetBodyLockInterface(), res.mBodyID);
        if (lock.Succeeded()) {
            const JPH::Vec3 nrm = lock.GetBody().GetWorldSpaceSurfaceNormal(res.mSubShapeID2, pt);
            out.normal[0] = nrm.GetX(); out.normal[1] = nrm.GetY(); out.normal[2] = nrm.GetZ();
        }
    }
    return ENGINE_PHYSICS_OK;
}

uint32_t readBounds(void* p, EnginePhysicsBounds* out, uint32_t max, uint32_t stride) {
    JoltWorld* w = W(p);
    if (!w || !out || stride < sizeof(EnginePhysicsBounds) || !w->physics) return 0;
    const JPH::BodyLockInterface& locks = w->physics->GetBodyLockInterfaceNoLock();
    uint32_t n = 0;
    for (auto it = w->bodies.upper_bound(w->boundsCursor); it != w->bodies.end() && n < max; ++it) {
        w->boundsCursor = it->first;
        JPH::BodyLockRead l(locks, it->second.id);
        if (!l.Succeeded()) continue;
        const JPH::AABox b = l.GetBody().GetWorldSpaceBounds();
        EnginePhysicsBounds& o = *rowAt<EnginePhysicsBounds>(out, n++, stride);
        std::memset(&o, 0, sizeof o);
        o.userId = it->second.userId;
        o.min[0] = b.mMin.GetX(); o.min[1] = b.mMin.GetY(); o.min[2] = b.mMin.GetZ();
        o.max[0] = b.mMax.GetX(); o.max[1] = b.mMax.GetY(); o.max[2] = b.mMax.GetZ();
        if (l.GetBody().IsActive()) o.flags |= ENGINE_PHYSICS_STATE_F_ACTIVE;
    }
    if (n < max) w->boundsCursor = 0;
    return n;
}

void getStats(void* p, EnginePhysicsStats* out) {
    JoltWorld* w = W(p);
    if (!w || !out) return;
    EnginePhysicsStats s;
    std::memset(&s, 0, sizeof s);
    s.structSize = out->structSize;
    s.bodies = (uint32_t)w->bodies.size();
    s.activeBodies = w->physics ? w->physics->GetNumActiveBodies(JPH::EBodyType::RigidBody) : 0;
    s.characters = (uint32_t)w->characters.size();
    s.capacityBodies = w->cap.bodies;
    s.capacityPairs = w->cap.pairs;
    s.capacityConstraints = w->cap.constraints;
    s.rebuilds = w->rebuilds;
    s.overflowSteps = w->overflowSteps;
    std::memcpy(out, &s, out->structSize < sizeof s ? out->structSize : sizeof s);
}

EnginePhysicsResult setParam(void*, uint64_t, uint32_t, double) { return ENGINE_PHYSICS_E_UNSUPPORTED; }

// ── Characters ──────────────────────────────────────────────────────────────
EnginePhysicsResult createCharacter(void* p, const EnginePhysicsCharacterDesc* in, EnginePhysicsCharacterId* out) {
    JoltWorld* w = W(p);
    if (!w || !in || !out) return ENGINE_PHYSICS_E_INVALID;
    const EnginePhysicsCharacterDesc d = readStruct(in);
    const float radius = std::max(0.05f, d.radius);
    const float halfCyl = std::max(0.0f, d.height * 0.5f - radius);
    JPH::ShapeRefC capsule = JPH::CapsuleShapeSettings(halfCyl, radius).Create().Get();
    JPH::ShapeRefC shape = JPH::RotatedTranslatedShapeSettings(JPH::Vec3(0, d.height * 0.5f, 0),
                                                               JPH::Quat::sIdentity(), capsule).Create().Get();
    // Each character has an inner body (below): the world holds it too.
    w->ensureWorld((uint32_t)(w->bodies.size() + w->characters.size()) + 1,
                   w->movable + (uint32_t)w->characters.size() + 1);
    if (!w->physics) return ENGINE_PHYSICS_E_OUT_OF_MEMORY;
    JoltWorld::Character c;
    c.settings = new JPH::CharacterVirtualSettings();
    c.settings->mShape = shape;
    c.settings->mMaxSlopeAngle = JPH::DegreesToRadians(d.maxSlopeDeg);
    c.settings->mMass = d.mass;
    // A body that follows the capsule, so rays and other characters stop at
    // it (WO-124): a CharacterVirtual alone is in no query. Jolt keeps it out
    // of its own character's sweep.
    c.settings->mInnerBodyShape = shape;
    c.settings->mInnerBodyLayer = Layers::DYNAMIC;
    c.ch = new JPH::CharacterVirtual(c.settings.GetPtr(), JPH::RVec3(d.position[0], d.position[1], d.position[2]),
                                     JPH::Quat::sIdentity(), w->physics.get());
    c.userId = d.userId;
    c.gravityScale = d.gravityScale;
    c.stepHeight = d.stepHeight;
    const EnginePhysicsCharacterId h = w->nextCharacter++;
    w->characters[h] = std::move(c);
    w->wakeCharacters();   // its inner body is a new body in the world
    *out = h;
    return ENGINE_PHYSICS_OK;
}

EnginePhysicsResult destroyCharacter(void* p, EnginePhysicsCharacterId h) {
    JoltWorld* w = W(p);
    if (!w) return ENGINE_PHYSICS_E_INVALID;
    if (!w->characters.erase(h)) return ENGINE_PHYSICS_E_NOT_FOUND;
    w->wakeCharacters();   // its inner body left the world
    return ENGINE_PHYSICS_OK;
}

EnginePhysicsResult writeCharacters(void* p, const EnginePhysicsCharacterWrite* rows, uint32_t count, uint32_t stride) {
    JoltWorld* w = W(p);
    if (!w || (count && (!rows || stride < sizeof(EnginePhysicsCharacterWrite)))) return ENGINE_PHYSICS_E_INVALID;
    EnginePhysicsResult r = ENGINE_PHYSICS_OK;
    for (uint32_t i = 0; i < count; ++i) {
        const EnginePhysicsCharacterWrite& wr = *rowAt<EnginePhysicsCharacterWrite>(rows, i, stride);
        auto it = w->characters.find(wr.character);
        if (it == w->characters.end()) { r = ENGINE_PHYSICS_E_NOT_FOUND; continue; }
        JoltWorld::Character& c = it->second;
        switch (wr.op) {
        case ENGINE_PHYSICS_CHAR_SET_MOVE: c.desiredHoriz = JPH::Vec3(wr.vector[0], 0, wr.vector[2]); break;
        case ENGINE_PHYSICS_CHAR_JUMP: if (c.grounded) { c.vertVel = wr.vector[1]; c.resting = false; } break;
        case ENGINE_PHYSICS_CHAR_SET_ROTATION: {
            // Only the turn about the character's up: pitch and roll belong to
            // the camera, and pushing them tilted the capsule through ceilings.
            JPH::Quat heading;
            const JPH::Quat q = JPH::Quat(wr.vector[0], wr.vector[1], wr.vector[2], wr.vector[3]).Normalized();
            if (twistAbout(q, c.ch->GetUp(), heading) && heading != c.ch->GetRotation()) {
                c.ch->SetRotation(heading);
                c.resting = false;   // a turned shape may meet what it did not
            }
            break;
        }
        case ENGINE_PHYSICS_CHAR_TELEPORT:
            c.ch->SetPosition(JPH::RVec3(wr.vector[0], wr.vector[1], wr.vector[2]));
            c.ch->SetLinearVelocity(JPH::Vec3::sZero());
            c.vertVel = 0.0f;
            c.desiredHoriz = JPH::Vec3::sZero();
            c.resting = false;
            break;
        default:
            r = ENGINE_PHYSICS_E_INVALID;
        }
    }
    return r;
}

uint32_t readCharacters(void* p, EnginePhysicsCharacterState* out, uint32_t max, uint32_t stride) {
    JoltWorld* w = W(p);
    if (!w || !out || stride < sizeof(EnginePhysicsCharacterState)) return 0;
    uint32_t n = 0;
    for (auto it = w->characters.upper_bound(w->charCursor); it != w->characters.end() && n < max; ++it) {
        w->charCursor = it->first;
        EnginePhysicsCharacterState& s = *rowAt<EnginePhysicsCharacterState>(out, n++, stride);
        std::memset(&s, 0, sizeof s);
        s.character = it->first;
        s.userId = it->second.userId;
        const JPH::RVec3 pos = it->second.ch->GetPosition();
        const JPH::Quat q = it->second.ch->GetRotation();
        s.position[0] = (float)pos.GetX(); s.position[1] = (float)pos.GetY(); s.position[2] = (float)pos.GetZ();
        s.rotation[0] = q.GetX(); s.rotation[1] = q.GetY(); s.rotation[2] = q.GetZ(); s.rotation[3] = q.GetW();
        if (it->second.grounded) s.flags |= ENGINE_PHYSICS_CHAR_F_GROUNDED;
    }
    if (n < max) w->charCursor = 0;
    return n;
}

const EnginePhysicsProviderV1 kTable = {
    (uint32_t)sizeof(EnginePhysicsProviderV1), ENGINE_PHYSICS_PROVIDER_V, "jolt",
    ENGINE_PHYSICS_CAP_DETERMINISTIC | ENGINE_PHYSICS_CAP_CHARACTERS | ENGINE_PHYSICS_CAP_SIMULATES |
        ENGINE_PHYSICS_CAP_SENSORS,
    0u,
    create, destroy, createBody, destroyBody, writeBodies, step, readBodies, readContacts,
    getBodyState, raycast, readBounds, getStats, setParam,
    createCharacter, destroyCharacter, writeCharacters, readCharacters,
};

}  // namespace

extern "C" const EnginePhysicsProviderV1* enginePhysicsJoltProvider(void) { return &kTable; }
