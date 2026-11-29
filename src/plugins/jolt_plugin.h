#pragma once
#include <memory>
#include <algorithm>
#include <map>
#include <set>
#include <utility>
#include <unordered_map>
#include <thread>

#include "runtime/plugin.h"
#include "core/logger.h"
#include "core/memory/mem.h"
#include "components/collision_events.h"
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include "components/rigid_body.h"
#include "components/character_controller.h"
#include "core/transform.h"
#include "components/transform_hierarchy.h"
#include "components/change_stream.h"   // marked writes (WO-072)
#include <cstring>

// Jolt headers — Jolt.h must be first
#include <Jolt/Jolt.h>
#include <Jolt/RegisterTypes.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/TempAllocator.h>
#include "physics/jolt_jobs_adapter.h"   // physics on the engine job pool
#include "physics/physics_host_services.h"   // the pool, through the provider's host services
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Collision/ShapeFilter.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Body/BodyLock.h>

#include "runtime/scripting/script_services.h"
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Body/BodyLock.h>

#include "runtime/scripting/script_services.h"
#include "runtime/provider_registry.h"   // ProviderContext (WO-087)
#include "core/debug_draw.h"              // the engine's line collector, not a renderer's
#include <algorithm>

// ── Physics layers ─────────────────────────────────────────────────────────
namespace PhysLayers {
    static constexpr JPH::ObjectLayer STATIC  = 0;
    static constexpr JPH::ObjectLayer DYNAMIC = 1;
    static constexpr JPH::uint        COUNT   = 2;
}
namespace BPLayers {
    static constexpr JPH::BroadPhaseLayer STATIC  {0};
    static constexpr JPH::BroadPhaseLayer DYNAMIC {1};
    static constexpr JPH::uint            COUNT   = 2;
}

// ── BodyID hasher (v5.2.0 has no built-in hasher) ─────────────────────────
struct BodyIDHash {
    size_t operator()(JPH::BodyID id) const noexcept {
        return std::hash<uint32_t>()(id.GetIndexAndSequenceNumber());
    }
};

// ── Required Jolt interface implementations ────────────────────────────────
class BPLayerInterfaceImpl final : public JPH::BroadPhaseLayerInterface {
public:
    BPLayerInterfaceImpl() {
        m_map[PhysLayers::STATIC]  = BPLayers::STATIC;
        m_map[PhysLayers::DYNAMIC] = BPLayers::DYNAMIC;
    }
    JPH::uint            GetNumBroadPhaseLayers()                const override { return BPLayers::COUNT; }
    JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer l)  const override { return m_map[l]; }
#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
    const char* GetBroadPhaseLayerName(JPH::BroadPhaseLayer l)   const override {
        return (l == BPLayers::STATIC) ? "STATIC" : "DYNAMIC";
    }
#endif
private:
    JPH::BroadPhaseLayer m_map[PhysLayers::COUNT];
};

class ObjVsBPFilter final : public JPH::ObjectVsBroadPhaseLayerFilter {
public:
    bool ShouldCollide(JPH::ObjectLayer obj, JPH::BroadPhaseLayer bp) const override {
        if (obj == PhysLayers::STATIC)  return (bp == BPLayers::DYNAMIC);
        if (obj == PhysLayers::DYNAMIC) return true;
        return false;
    }
};

class ObjLayerPairFilter final : public JPH::ObjectLayerPairFilter {
public:
    bool ShouldCollide(JPH::ObjectLayer a, JPH::ObjectLayer b) const override {
        return !(a == PhysLayers::STATIC && b == PhysLayers::STATIC);
    }
};

// ── Collision event pair ──────────────────────────────────────────────────
struct CollisionPair { JPH::BodyID a, b; bool enter; };

// ── JoltPlugin ─────────────────────────────────────────────────────────────
class JoltPlugin final : public IEnginePlugin, public IPhysicsService {
public:
    const char* name()    const override { return "Physics"; }
    const char* version() const override { return "0.1.0-jolt5"; }

    // Made by the registry with the engine's context (WO-087); a test may make
    // one with none, and then it draws no debug shapes.
    JoltPlugin() = default;
    explicit JoltPlugin(const providers::ProviderContext& c) : m_debugDraw(c.debugDraw) {}

    // Body bounds as debug lines, each frame, into the ENGINE's collector
    // (core/debug_draw.h): green awake, grey asleep. Physics never learns which
    // renderer draws them, or whether one does (provider-abi.md rule 9).
    void setDrawBodies(bool on) { m_drawBodies = on; }
    bool drawBodies() const { return m_drawBodies; }

    void onFrame(flecs::world&, float) override {
        if (!m_drawBodies || !m_debugDraw || !m_physics) return;
        const JPH::BodyLockInterface& locks = m_physics->GetBodyLockInterfaceNoLock();
        for (const auto& [entity, bid] : m_entityToBody) {
            (void)entity;
            JPH::BodyLockRead l(locks, bid);
            if (!l.Succeeded()) continue;
            const JPH::AABox b = l.GetBody().GetWorldSpaceBounds();
            const JPH::Vec3 c = b.GetCenter(), e = b.GetExtent();
            m_debugDraw->box({c.GetX(), c.GetY(), c.GetZ()}, {e.GetX(), e.GetY(), e.GetZ()},
                             l.GetBody().IsActive() ? dbg::packRGBA(0.2f, 1.0f, 0.3f)
                                                    : dbg::packRGBA(0.5f, 0.5f, 0.5f));
        }
    }

    void onAttach(RuntimeContext&) override {
        // All Jolt allocations land in the Physics heap (function pointers,
        // set before the Factory — the first thing Jolt allocates).
        JPH::Allocate   = [](size_t s) { return mem::alloc(s, 16, mem::Tag::Physics); };
        // 16 on realloc too: Jolt's JPH::Allocate contract is 16-byte
        // alignment, and it grows arrays of 16-byte types (CharacterVirtual::
        // Contact) with Reallocate. At 8 those segfaulted in SSE code on x86-64
        // (determinism_gate, sim_replay on Linux x64; UBSan on macOS, WO-038).
        JPH::Reallocate = [](void* p, size_t, size_t n) {
            return p ? mem::realloc(p, n, 16) : mem::alloc(n, 16, mem::Tag::Physics);
        };
        JPH::Free            = [](void* p) { mem::free(p); };
        JPH::AlignedAllocate = [](size_t s, size_t a) { return mem::alloc(s, a, mem::Tag::Physics); };
        JPH::AlignedFree     = [](void* p) { mem::free(p); };
        JPH::Factory::sInstance = new JPH::Factory();
        JPH::RegisterTypes();
        LOG_SUCCESS("Physics", "Jolt %d.%d.%d attached",
            JPH_VERSION_MAJOR, JPH_VERSION_MINOR, JPH_VERSION_PATCH);
    }

    void onDetach() override {
        JPH::UnregisterTypes();
        delete JPH::Factory::sInstance;
        JPH::Factory::sInstance = nullptr;
        LOG_INFO("Physics", "Jolt detached");
    }

    // ── Capacity GROWS WITH CONTENT (WO-050; sizes from WO-048) ──────────
    // Nothing is allocated until the first body or character exists: an empty
    // or 2D game with no physics content pays nothing. The world used to be
    // created at simulation start with capacity for 65 536 bodies, 65 536 body
    // pairs, 20 480 contact constraints and a 64 MB temp allocator: 78 MB
    // live in an empty project, sized for WO-048's 2 000-box piles.
    //
    // Jolt cannot resize a PhysicsSystem after Init, so growth is a REBUILD
    // (rebuildWorld): a new system at a larger tier, every body re-added in
    // entity order with its velocities (deterministic), characters re-created,
    // and collision events carried across (m_touching). It happens when a body
    // would not fit, or when a step reports a full cache (Jolt drops the
    // contacts that do not fit, so the next step runs at the larger size).
    //
    //   * bodies: the next power of two at least twice the count, min 1 024
    //   * contacts are sized from the MOVABLE (dynamic + kinematic) bodies,
    //     because two statics never touch. WO-048 measured the worst case
    //     known, boxes in dense piles, at ~4 contact constraints per box; the
    //     plan is 8 constraints and 16 body pairs per movable body (Jolt asks
    //     for pairs "much higher than the max amount of contact points"),
    //     rounded up to a power of two. The world rebuilds when the movable
    //     count outgrows that plan, BEFORE anything overflows.
    //   * the TEMP allocator holds the per-step constraint array: ~1 KB per
    //     constraint (Jolt's samples: 10 MB for 10 240), WITH A MALLOC
    //     FALLBACK so an underestimate costs a malloc, not std::abort.
    // PROACTIVE, BECAUSE JOLT ASSERTS: in builds with Jolt asserts on, any
    // update error traps (PhysicsSystem.cpp), so "overflow, then grow" is not
    // a mechanism there. Where asserts are off, a step that still overflows
    // (denser than 8 per body) grows the world for the next step and says so.
    struct Capacity { uint32_t bodies = 0, pairs = 0, constraints = 0; };
    static constexpr uint32_t kMinBodies       = 1024;
    static constexpr uint32_t kMinPairs        = 1024;
    static constexpr uint32_t kMinConstraints  = 512;
    static constexpr uint32_t kConstraintsPerMovable = 8;
    static constexpr uint32_t kPairsPerMovable       = 16;
    static constexpr uint32_t kBodyCeiling     = 1u << 21;
    static constexpr uint32_t kPairCeiling     = 1u << 21;
    static constexpr uint32_t kConstraintCeiling = 1u << 20;
    static constexpr uint32_t kTempBytesPerConstraint = 1024;
    static constexpr uint32_t kMinTempBytes    = 256u * 1024;

    static uint32_t pow2AtLeast(uint32_t n) {
        uint32_t p = 1;
        while (p < n && p < (1u << 31)) p <<= 1;
        return p;
    }
    static Capacity capacityFor(uint32_t bodies, uint32_t movable) {
        Capacity c;
        c.bodies      = std::min(kBodyCeiling, pow2AtLeast(std::max(kMinBodies, bodies * 2)));
        c.pairs       = std::min(kPairCeiling,
                                 pow2AtLeast(std::max(kMinPairs, movable * kPairsPerMovable)));
        c.constraints = std::min(kConstraintCeiling,
                                 pow2AtLeast(std::max(kMinConstraints, movable * kConstraintsPerMovable)));
        return c;
    }
    // How many movable bodies a capacity was planned for.
    static uint32_t plannedMovableFor(const Capacity& c) {
        return std::min(c.constraints / kConstraintsPerMovable, c.pairs / kPairsPerMovable);
    }
    uint32_t plannedMovable() const { return plannedMovableFor(m_cap); }
    // What the world is sized for now; zeroes before it exists. For tests and
    // the Plugins panel.
    Capacity capacity() const { return m_cap; }
    uint32_t rebuildCount() const { return m_rebuilds; }

    void onSimulationStart(flecs::world& ecs) override {
        m_simRunning = true;
        ecs.set<PhysicsServiceRef>({ this });   // publish to the script backend

        // Size the world for what the scene holds, or create none at all.
        uint32_t n = 0, movable = 0;
        ecs.query_builder<const RigidBody>().build().each([&](const RigidBody& rb) {
            ++n;
            if (rb.bodyType != PhysicsBodyType::Static) ++movable;
        });
        ecs.query_builder<const CharacterController>().build()
            .each([&](const CharacterController&) { ++n; ++movable; });
        if (n > 0) ensureWorld(n, movable);

        ecs.query_builder<const Transform, const RigidBody>().build()
            .each([this](flecs::entity e, const Transform& t, const RigidBody& rb) {
                spawnBody(e, t, rb);
            });

        ecs.query_builder<const Transform, const CharacterController>().build()
            .each([this](flecs::entity e, const Transform& t, const CharacterController& cc) {
                spawnCharacter(e, t, cc);
            });

        // Cached for the per-step runtime sync (clones/spawns during play).
        m_bodySyncQ = ecs.query_builder<const Transform, const RigidBody>().build();
        m_charSyncQ = ecs.query_builder<const Transform, const CharacterController>().build();

        if (m_physics) m_physics->OptimizeBroadPhase();
        LOG_SUCCESS("Physics", "Simulation start — %d bodies%s", (int)m_entityToBody.size(),
                    m_physics ? "" : " (no physics content: nothing allocated)");
    }

    // The world exists and fits `bodies` bodies, `movable` of them movable;
    // creating it, or growing it before anything would overflow.
    void ensureWorld(uint32_t bodies, uint32_t movable) {
        if (!m_physics) { createSystem(capacityFor(bodies, movable)); return; }
        const bool needBodies  = bodies > m_cap.bodies && m_cap.bodies < kBodyCeiling;
        const bool needContact = movable > plannedMovable() && m_cap.constraints < kConstraintCeiling;
        if (!needBodies && !needContact) return;
        const Capacity want = capacityFor(bodies, movable);
        Capacity c;
        c.bodies      = std::max(m_cap.bodies, want.bodies);
        c.pairs       = std::max(m_cap.pairs, want.pairs);
        c.constraints = std::max(m_cap.constraints, want.constraints);
        rebuildWorld(c, needBodies ? "bodies" : "movable bodies");
    }

    void createSystem(Capacity c) {
        m_cap = c;
        m_tempAllocator = std::make_unique<JPH::TempAllocatorImplWithMallocFallback>(
            std::max(kMinTempBytes, c.constraints * kTempBytesPerConstraint));
        // Physics runs on the ENGINE pool (see jolt_jobs_adapter.h) — Jolt
        // spawns no threads of its own.
        if (!m_jobSystem)
            m_jobSystem = std::make_unique<JoltJobsAdapter>(
                JPH::cMaxPhysicsJobs, JPH::cMaxPhysicsBarriers, &m_host);
        m_physics = std::make_unique<JPH::PhysicsSystem>();
        m_physics->Init(c.bodies, 0, c.pairs, c.constraints,
            m_bpInterface, m_objVsBP, m_objPairFilter);
        m_physics->SetGravity(JPH::Vec3(0.0f, -9.81f, 0.0f));
        m_contactListener.owner = this;
        m_physics->SetContactListener(&m_contactListener);
    }

    // Jolt cannot grow a PhysicsSystem, so: snapshot, rebuild larger, re-add.
    // Called between steps (never inside Update), on the main thread.
    void rebuildWorld(Capacity c, const char* why) {
        if (m_jobSystem && !m_jobSystem->drain()) {
            LOG_ERROR("Physics", "cannot grow the physics world: jobs did not drain");
            return;
        }
        // Bodies in ENTITY order (m_entityToBody is a std::map), so the new
        // BodyIDs are assigned the same way in every run.
        struct Snap { flecs::entity_t e; JPH::BodyCreationSettings s; bool active; };
        std::vector<Snap> bodies;
        bodies.reserve(m_entityToBody.size());
        for (auto& [eid, bid] : m_entityToBody) {
            JPH::BodyLockRead l(m_physics->GetBodyLockInterface(), bid);
            if (l.Succeeded())
                bodies.push_back({eid, l.GetBody().GetBodyCreationSettings(), l.GetBody().IsActive()});
        }
        struct CSnap { flecs::entity_t e; JPH::RVec3 p; JPH::Quat r; JPH::Vec3 v; };
        std::vector<CSnap> chars;
        for (auto& [eid, ch] : m_characters)
            chars.push_back({eid, ch->GetPosition(), ch->GetRotation(), ch->GetLinearVelocity()});

        // Contacts already reported this frame (earlier substeps) name OLD
        // BodyIDs: carry them across by entity.
        std::vector<std::pair<std::pair<flecs::entity_t, flecs::entity_t>, bool>> pending;
        {
            std::lock_guard lock(m_collisionMutex);
            for (const CollisionPair& p : m_pendingCollisions) {
                auto a = m_bodyToEntity.find(p.a), b = m_bodyToEntity.find(p.b);
                if (a != m_bodyToEntity.end() && b != m_bodyToEntity.end())
                    pending.push_back({{a->second, b->second}, p.enter});
            }
            m_pendingCollisions.clear();
        }

        m_characters.clear();   // they hold the old system: release first
        m_entityToBody.clear();
        m_bodyToEntity.clear();
        m_physics.reset();
        const Capacity old = m_cap;
        createSystem(c);

        auto& bi = m_physics->GetBodyInterface();
        for (const Snap& b : bodies) {
            // SLEEP STATE IS PRESERVED, and the event bookkeeping depends on it.
            // In this Jolt a body going to sleep reports its contacts as ENDED,
            // so a sleeping pile has no contacts in m_touching. Waking it here
            // would re-detect them as new (measured: ten resting boxes each
            // entered the floor again, then exited when they slept). An active
            // body is re-added active, so its first step re-detects what it was
            // touching, and m_touching marks those as re-reports.
            const JPH::BodyID bid = bi.CreateAndAddBody(b.s,
                b.active ? JPH::EActivation::Activate : JPH::EActivation::DontActivate);
            if (bid.IsInvalid()) continue;
            m_entityToBody[b.e] = bid;
            m_bodyToEntity[bid] = b.e;
        }
        m_physics->OptimizeBroadPhase();
        for (const CSnap& cs : chars) {
            auto st = m_charState.find(cs.e);
            if (st == m_charState.end() || !st->second.settings) continue;
            JPH::Ref<JPH::CharacterVirtual> ch = new JPH::CharacterVirtual(
                st->second.settings.GetPtr(), cs.p, cs.r, m_physics.get());
            ch->SetLinearVelocity(cs.v);
            m_characters[cs.e] = ch;
        }
        {
            std::lock_guard lock(m_collisionMutex);
            for (const auto& [ents, enter] : pending) {
                auto a = m_entityToBody.find(ents.first), b = m_entityToBody.find(ents.second);
                if (a != m_entityToBody.end() && b != m_entityToBody.end())
                    m_pendingCollisions.push_back({a->second, b->second, enter});
            }
        }
        m_touchingAtRebuild = m_touching;
        m_suppressReadds    = true;
        m_stepsSinceRebuild = 0;
        ++m_rebuilds;
        LOG_INFO("Physics", "world grown (%s): bodies %u->%u, pairs %u->%u, constraints %u->%u "
                 "(%zu bodies, %zu characters re-added)", why, old.bodies, c.bodies,
                 old.pairs, c.pairs, old.constraints, c.constraints, bodies.size(), chars.size());
    }

    // A step reported a full cache: grow what filled, for the NEXT step.
    void growForOverflow(JPH::EPhysicsUpdateError err) {
        Capacity c = m_cap;
        if ((uint32_t)err & (uint32_t)JPH::EPhysicsUpdateError::BodyPairCacheFull)
            c.pairs = std::min(kPairCeiling, c.pairs * 4);
        if ((uint32_t)err & ((uint32_t)JPH::EPhysicsUpdateError::ManifoldCacheFull |
                             (uint32_t)JPH::EPhysicsUpdateError::ContactConstraintsFull))
            c.constraints = std::min(kConstraintCeiling, c.constraints * 4);
        if (c.pairs != m_cap.pairs || c.constraints != m_cap.constraints)
            rebuildWorld(c, "contacts");
    }

    void onSimulationStop() override {
        m_simRunning = false;
        if (!m_physics) {                      // nothing was ever allocated
            m_bodySyncQ = {};
            m_charSyncQ = {};
            m_charState.clear();
            m_warnedSpawn.clear();
            m_touching.clear();
            m_accumulator = 0.0f;
            return;
        }
        // ── DRAIN FIRST, while everything the jobs touch is still alive ─────
        // QueueJob is fire-and-forget, so a `physics.job` can still be running
        // here. It holds a Job* from the adapter's free list and steps a
        // PhysicsSystem this function is about to destroy, so the wait belongs
        // BEFORE both — not at m_jobSystem.reset() further down, which would
        // free m_physics out from under it.
        //
        // On a stall we LEAK the adapter rather than free it under a live job.
        // The alternative is aborting, and this runs from the editor's Stop
        // button: killing the process there costs the user their unsaved scene,
        // while leaking one job list costs a few KB in a session that is
        // already in trouble.
        //
        // ── WHAT THE LEAK ACTUALLY BUYS, stated exactly ────────────────────
        // It keeps alive what the adapter owns: the Job the worker is inside,
        // the free list backing it, m_queued and m_deferred. It does NOT make
        // a stalled job safe, and an earlier version of this comment implied it
        // did. That job runs
        //
        //     step->mContext->mPhysicsSystem->JobFindCollisions(step, ...)
        //
        // which also reaches m_physics — reset a few lines below — and `step`,
        // a PhysicsUpdateContext that lived on PhysicsSystem::Update's stack
        // and was gone before this function was ever called. Leaking m_physics
        // too would not close that: the context dangles first.
        //
        // So the honest framing is that a 30-second stall is already undefined
        // behaviour, and this removes ONE of several dangling pointers. It is
        // chosen not because it makes the failure safe but because it makes it
        // survivable often enough for the user to save, where abort never is.
        if (m_jobSystem && !m_jobSystem->drain()) {
            LOG_ERROR("Physics", "physics jobs did not finish in 30s — leaking "
                                 "the job adapter rather than freeing it under "
                                 "them. This removes ONE dangling pointer, not "
                                 "all of them: the pool is stuck and the "
                                 "process is already in undefined behaviour. "
                                 "Save your work and restart.");
            (void)m_jobSystem.release();     // deliberate, see above
        }
        auto& bi = m_physics->GetBodyInterface();
        for (auto& [eid, bid] : m_entityToBody) {
            bi.RemoveBody(bid);
            bi.DestroyBody(bid);
        }
        m_entityToBody.clear();
        m_bodyToEntity.clear();
        m_characters.clear();   // JPH::Ref releases each CharacterVirtual
        m_charState.clear();
        m_warnedSpawn.clear();
        m_bodySyncQ = {};        // queries must die before their world
        m_charSyncQ = {};
        m_physics.reset();
        m_jobSystem.reset();     // already drained above; its dtor's wait is a no-op
        m_tempAllocator.reset();
        m_cap = {};
        m_movable = 0;
        m_touching.clear();
        m_touchingAtRebuild.clear();
        m_suppressReadds = false;
        m_accumulator = 0.0f;
        LOG_INFO("Physics", "Simulation stop");
    }

    void onPhysicsStep(flecs::world& ecs, float dt) override {
        if (!m_simRunning) return;
        syncRuntimeBodies(ecs);   // entities cloned/destroyed DURING play
        if (!m_physics) { m_accumulator = 0.0f; return; }   // still no content
        m_accumulator += dt;
        int steps = 0;
        while (m_accumulator >= kFixedDt && steps < 4) {
            // ECS -> physics, once per SUBSTEP and not once per call. A
            // kinematic target is reached by velocity over the substep's dt, so
            // pushing it once and then stepping four times would overshoot by
            // three: the body would keep the velocity that got it there. Re-
            // targeting each substep drives it to zero on arrival instead.
            pushEcsToPhysics(ecs);
            const JPH::EPhysicsUpdateError err = m_physics->Update(kFixedDt, 1,
                m_tempAllocator.get(), m_jobSystem.get());
            reportUpdateErrors(err);
            ++m_stepsSinceRebuild;
            if (err != JPH::EPhysicsUpdateError::None) growForOverflow(err);
            updateCharacters(kFixedDt);
            m_accumulator -= kFixedDt;
            ++steps;
        }
        writeBackTransforms(ecs);
        writeBackCharacters(ecs);
    }

    // Bodies are born at sim start — but gameplay CLONES entities mid-play
    // (spawners) and destroys them (deaths). Without this sync, runtime
    // spawns are GHOSTS (raycasts pass through: "shot -> miss" on spawned
    // zombies) and despawned entities leave invisible colliders behind.
    void syncRuntimeBodies(flecs::world& ecs) {
        m_bodySyncQ.each([this](flecs::entity e, const Transform& t,
                                const RigidBody& rb) {
            if (!m_entityToBody.count(e.id())) spawnBody(e, t, rb);
        });
        m_charSyncQ.each([this](flecs::entity e, const Transform& t,
                                const CharacterController& cc) {
            if (!m_characters.count(e.id())) spawnCharacter(e, t, cc);
        });
        if (!m_physics) return;   // no content yet: nothing to remove
        auto& bi = m_physics->GetBodyInterface();
        for (auto it = m_entityToBody.begin(); it != m_entityToBody.end();) {
            if (!ecs.entity(it->first).is_alive()) {
                if (bi.GetMotionType(it->second) != JPH::EMotionType::Static && m_movable) --m_movable;
                m_bodyToEntity.erase(it->second);
                bi.RemoveBody(it->second);
                bi.DestroyBody(it->second);
                it = m_entityToBody.erase(it);
            } else ++it;
        }
        for (auto it = m_characters.begin(); it != m_characters.end();) {
            if (!ecs.entity(it->first).is_alive()) {
                m_charState.erase(it->first);
                it = m_characters.erase(it);
            } else ++it;
        }
    }

    // Post-step: publish this frame's contacts as CollisionEvents components.
    // Runs before LuaScriptPlugin::onPostPhysics (Physics is registered first),
    // so scripts read a fresh, complete event set.
    void onPostPhysics(flecs::world& ecs) override {
        if (!m_physics) return;
        flushCollisionEvents(ecs);
    }

    // ── Stats (UI-free — the editor's Plugins panel reads these) ────────
    bool simulationActive() const { return m_simRunning; }
    int  bodyCount()        const { return (int)m_entityToBody.size(); }
    // Physics steps whose update reported a full cache (contacts dropped).
    uint64_t updateErrorSteps() const { return m_updateErrorSteps; }
    static constexpr float fixedTimestep() { return kFixedDt; }

    // ── IPhysicsService (scripts reach these through ScriptHost) ────────
    // Bodies are keyed by entity_t, so these need only the id — the world
    // arg is unused here (a backend that touched components would resolve it).
    void applyImpulse(flecs::world&, flecs::entity_t e, float x, float y, float z) override {
        if (!m_physics) return;
        auto it = m_entityToBody.find(e);
        if (it == m_entityToBody.end()) return;
        auto& bi = m_physics->GetBodyInterface();
        bi.ActivateBody(it->second);
        bi.AddImpulse(it->second, JPH::Vec3(x, y, z));
    }
    void setVelocity(flecs::world&, flecs::entity_t e, float x, float y, float z) override {
        if (!m_physics) return;
        auto it = m_entityToBody.find(e);
        if (it == m_entityToBody.end()) return;
        auto& bi = m_physics->GetBodyInterface();
        bi.ActivateBody(it->second);
        bi.SetLinearVelocity(it->second, JPH::Vec3(x, y, z));
    }
    bool getVelocity(flecs::world&, flecs::entity_t e, float& x, float& y, float& z) override {
        if (!m_physics) return false;
        auto it = m_entityToBody.find(e);
        if (it == m_entityToBody.end()) return false;
        JPH::Vec3 v = m_physics->GetBodyInterface().GetLinearVelocity(it->second);
        x = v.GetX(); y = v.GetY(); z = v.GetZ();
        return true;
    }
    RaycastHit raycast(float ox, float oy, float oz,
                       float dx, float dy, float dz, float maxDist) override {
        RaycastHit out;
        if (!m_physics) return out;
        JPH::Vec3 dir(dx, dy, dz);
        float len = dir.Length();
        if (len < 1e-6f || maxDist <= 0.0f) return out;
        dir = dir / len;                                       // normalize, extend by maxDist
        JPH::RRayCast ray(JPH::RVec3(ox, oy, oz), dir * maxDist);
        JPH::RayCastResult res;
        if (!m_physics->GetNarrowPhaseQuery().CastRay(ray, res)) return out;

        out.hit      = true;
        out.distance = res.mFraction * maxDist;
        JPH::RVec3 pt = ray.GetPointOnRay(res.mFraction);
        out.point[0] = (float)pt.GetX(); out.point[1] = (float)pt.GetY(); out.point[2] = (float)pt.GetZ();

        JPH::BodyLockRead lock(m_physics->GetBodyLockInterface(), res.mBodyID);
        if (lock.Succeeded()) {
            JPH::Vec3 n = lock.GetBody().GetWorldSpaceSurfaceNormal(res.mSubShapeID2, pt);
            out.normal[0] = n.GetX(); out.normal[1] = n.GetY(); out.normal[2] = n.GetZ();
        }
        auto it = m_bodyToEntity.find(res.mBodyID);
        out.entity = (it != m_bodyToEntity.end()) ? (uint64_t)it->second : 0;
        return out;
    }

    // Diagnostic: the rotation the CharacterVirtual is ACTUALLY holding, which
    // is the only way to see BUG-0059 from outside. The controller's shape is a
    // centred capsule, radially symmetric about the axis anything upright turns
    // around, so a rotation that never arrives changes no collision result a
    // test could observe — which is exactly why the bug survived. Returns false
    // when the entity has no character.
    bool characterRotation(flecs::entity_t e, float qXYZW[4]) const {
        auto it = m_characters.find(e);
        if (it == m_characters.end()) return false;
        const JPH::Quat q = it->second->GetRotation();
        qXYZW[0] = q.GetX(); qXYZW[1] = q.GetY();
        qXYZW[2] = q.GetZ(); qXYZW[3] = q.GetW();
        return true;
    }

    // ── Teleport (BUG-0057's answer) ────────────────────────────────────
    // Moves the BACKEND's pose only; the caller updates Transform and the
    // interpolation history, because those are ECS state this plugin should not
    // be the second writer of. Velocity is cleared in both branches — for a
    // dynamic body because momentum carried across a teleport is a bug, and for
    // a character because a fall in progress must not resume at the
    // destination.
    bool teleport(flecs::world& w, flecs::entity_t e,
                  float x, float y, float z, const float* q) override {
        if (!m_physics) return false;
        if (auto ch = m_characters.find(e); ch != m_characters.end()) {
            // The character's reference point is the FEET, footOffset below the
            // render origin — the same conversion spawnCharacter makes, and
            // writeBackCharacters undoes. Teleporting to the raw position would
            // sink or float the character by that offset every time.
            float foot = 0.0f;
            if (const CharacterController* cc =
                    w.entity(e).try_get<CharacterController>())
                foot = cc->footOffset;
            ch->second->SetPosition(JPH::RVec3(x, y - foot, z));
            ch->second->SetLinearVelocity(JPH::Vec3::sZero());
            if (auto st = m_charState.find(e); st != m_charState.end()) {
                st->second.vertVel      = 0.0f;
                st->second.desiredHoriz = JPH::Vec3::sZero();
            }
            return true;
        }
        auto it = m_entityToBody.find(e);
        if (it == m_entityToBody.end()) return false;
        auto& bi = m_physics->GetBodyInterface();
        const JPH::Quat rot = q ? JPH::Quat(q[0], q[1], q[2], q[3])
                                : bi.GetRotation(it->second);
        // SetPositionAndRotation, NOT MoveKinematic: a teleport is a
        // discontinuity, and the whole point is that no velocity is implied by
        // it. Activated, so a sleeping body notices it has been moved.
        bi.SetPositionAndRotation(it->second, JPH::RVec3(x, y, z), rot,
                                  JPH::EActivation::Activate);
        bi.SetLinearVelocity(it->second, JPH::Vec3::sZero());
        bi.SetAngularVelocity(it->second, JPH::Vec3::sZero());
        return true;
    }

    // ── Character controller service (scripts -> ScriptHost -> here) ────
    void charMove(flecs::world&, flecs::entity_t e, float vx, float vz) override {
        auto it = m_charState.find(e);
        if (it != m_charState.end()) it->second.desiredHoriz = JPH::Vec3(vx, 0, vz);
    }
    void charJump(flecs::world&, flecs::entity_t e, float speed) override {
        auto it = m_charState.find(e);
        if (it != m_charState.end() && it->second.grounded) it->second.vertVel = speed;
    }
    bool charIsGrounded(flecs::world&, flecs::entity_t e) override {
        auto it = m_charState.find(e);
        return it != m_charState.end() && it->second.grounded;
    }

    static constexpr float kFixedDt = 1.0f / 60.0f;

    BPLayerInterfaceImpl m_bpInterface;
    ObjVsBPFilter        m_objVsBP;
    ObjLayerPairFilter   m_objPairFilter;

    std::unique_ptr<JPH::TempAllocator>     m_tempAllocator;
    Capacity                                m_cap;
    bool                                    m_simRunning = false;
    uint32_t                                m_rebuilds   = 0;
    uint32_t                                m_movable    = 0;   // dynamic + kinematic bodies
    // Entity pairs in contact, as the flushes have reported them. A rebuilt
    // world re-reports every contact as NEW on its first step; the flush after
    // a rebuild drops the re-report of a pair that was already touching
    // (m_touchingAtRebuild), and reports the end of any that did not come
    // back. Scripts therefore see no contact begin or end that did not happen.
    std::set<std::pair<flecs::entity_t, flecs::entity_t>> m_touching;
    std::set<std::pair<flecs::entity_t, flecs::entity_t>> m_touchingAtRebuild;
    bool                                    m_suppressReadds = false;
    uint32_t                                m_stepsSinceRebuild = 0;
    EnginePhysicsHostServices               m_host = physics::hostServices();   // outlives m_jobSystem
    std::unique_ptr<JoltJobsAdapter>        m_jobSystem;
    std::unique_ptr<JPH::PhysicsSystem>       m_physics;
    float                                      m_accumulator = 0.0f;

    flecs::query<const Transform, const RigidBody>           m_bodySyncQ;
    flecs::query<const Transform, const CharacterController> m_charSyncQ;
    // ── std::map, NOT unordered_map, and the reason is ITERATION order ─────
    // ORDERED ONLY WHERE THE ORDER IS OBSERVED. Both maps below are walked to
    // DRIVE the simulation, not merely looked up: syncRuntimeBodies destroys
    // bodies in m_entityToBody's order — and Jolt's own docs (Architecture.md)
    // require bodies to be added and removed in the same order for determinism,
    // because BodyID recycling feeds its contact sort — while updateCharacters
    // steps characters in m_characters' order, where character-vs-character
    // interaction makes that order observable.
    //
    // ── WHAT THIS IS AND IS NOT EVIDENCE FOR (corrected 2026-09-08) ────────
    // The original note here said an unordered_map's order "differed between
    // two runs in the same process". MEASURED, and that is not true: libc++'s
    // std::hash<uint64_t> is the identity function and is not seeded, so for
    // the same keys inserted in the same order the bucket layout — and the
    // iteration order — is identical, run to run and even process to process.
    // Reverting either map to unordered_map leaves the determinism gate GREEN,
    // including with the mid-run despawns added to exercise the destroy loop.
    // The divergence BUG-0054 actually measured was the CONTACT order, and the
    // sort in dispatchCollisionEvents is what fixed it.
    //
    // These stay ordered anyway, for a weaker but real reason: an
    // unordered_map's order is a function of INSERTION HISTORY and bucket
    // count, while std::map's is a function of the live key set alone. Two runs
    // that reach the same set of bodies by different spawn/despawn paths — a
    // streaming world, or A/B where a despawn lands in a different frame — get
    // the same order from one and not necessarily from the other. Jolt's own
    // Architecture.md asks for a consistent add/remove order for the same
    // reason: BodyID recycling feeds its contact sort.
    //
    // So: prior-art plus a robustness argument, NOT a measurement. Anyone
    // tempted to revert these should know the gate will not stop them.
    //
    // Cost: walked once per tick over tens to hundreds of entries; an RB-tree
    // walk is not measurable against CharacterVirtual::ExtendedUpdate. If it
    // ever is, keep a hash map for LOOKUP and add a sorted vector for
    // ITERATION — but only with a measurement.
    //
    // The LOOKUP-ONLY maps stay hashed: m_bodyToEntity below and m_charState
    // further down are only ever find/erase/operator[], never iterated, so
    // ordering them would buy no determinism and cost a tree descent on every
    // access. m_charState is the one to watch — it is looked up once per
    // character per fixed step, from INSIDE the loop over m_characters, whose
    // order already fixes the sequence.
    // Warn-once per entity for a refused spawn: syncRuntimeBodies retries every
    // step for as long as the entity exists, so without this it is one log line
    // per entity per frame.
    std::unordered_set<flecs::entity_t>                           m_warnedSpawn;
    dbg::DebugDraw*                                               m_debugDraw  = nullptr;  // ProviderContext
    bool                                                          m_drawBodies = false;
    std::map<flecs::entity_t, JPH::BodyID>                        m_entityToBody;
    std::unordered_map<JPH::BodyID, flecs::entity_t, BodyIDHash>  m_bodyToEntity;

    // Character controllers
    struct CharState {
        JPH::Vec3 desiredHoriz = JPH::Vec3::sZero();
        float     vertVel      = 0.0f;
        bool      grounded     = false;
        float     gravityScale = 1.0f;
        float     stepHeight   = 0.3f;
        JPH::Ref<JPH::CharacterVirtualSettings> settings;   // for rebuildWorld
    };
    std::map<flecs::entity_t, JPH::Ref<JPH::CharacterVirtual>>           m_characters;
    // Hashed on purpose — see the note on m_entityToBody. This one is never
    // iterated; updateCharacters reaches it as `m_charState[eid]` from inside
    // the walk over m_characters, so the sequence is already determined and
    // ordering this map would only add a tree descent per character per step.
    std::unordered_map<flecs::entity_t, CharState>                       m_charState;

    // ── Collision events (thread-safe queue) ───────────────────────────
    // ONE MUTEX, KEPT ON PURPOSE, WITH THE MEASUREMENT (WO-049). Jolt calls
    // OnContactAdded/Removed from all its workers, but only when a contact
    // STARTS or ENDS; persisting contacts take no lock. A sampling profile once
    // blamed ~580 samples of mutex wait on this lock, but that was BUG-0071:
    // piles that never settled made 3 100 starts and ends per tick. Settled,
    // sim_profile at scale 2 makes 27 per tick, and a 2.2 s sampling profile
    // shows 0 samples waiting here (all 284 mutex-wait samples were the job
    // adapter and Jolt's barrier). Per-thread buffers would buy nothing
    // measurable and add a merge. Revisit if a profile shows this lock again,
    // e.g. a game whose every tick is a burst of new contacts. (Decision record
    // DR-0010.)
    std::mutex                   m_collisionMutex;
    std::vector<CollisionPair>   m_pendingCollisions;

    struct ContactListenerImpl final : public JPH::ContactListener {
        JoltPlugin* owner = nullptr;
        JPH::ValidateResult OnContactValidate(
            const JPH::Body&, const JPH::Body&,
            JPH::RVec3Arg, const JPH::CollideShapeResult&) override {
            return JPH::ValidateResult::AcceptAllContactsForThisBodyPair;
        }
        void OnContactAdded(const JPH::Body& b1, const JPH::Body& b2,
            const JPH::ContactManifold&, JPH::ContactSettings&) override {
            std::lock_guard lock(owner->m_collisionMutex);
            owner->m_pendingCollisions.push_back({b1.GetID(), b2.GetID(), true});
        }
        void OnContactPersisted(const JPH::Body&, const JPH::Body&,
            const JPH::ContactManifold&, JPH::ContactSettings&) override {}
        void OnContactRemoved(const JPH::SubShapeIDPair& pair) override {
            std::lock_guard lock(owner->m_collisionMutex);
            owner->m_pendingCollisions.push_back(
                {pair.GetBody1ID(), pair.GetBody2ID(), false});
        }
    } m_contactListener;

    // Jolt reports a full cache by RETURN VALUE and then carries on without
    // the contacts that did not fit: bodies sink into each other and piles
    // jitter forever. The value used to be discarded, so a scene over the
    // limits misbehaved in silence (found by sim_profile: 2 000 boxes in piles
    // made 3 000 contact starts and ends per tick instead of 20). Each kind is
    // logged once per session, naming the limit to raise; the count stays
    // readable for tools.
    void reportUpdateErrors(JPH::EPhysicsUpdateError err) {
        if (err == JPH::EPhysicsUpdateError::None) return;
        ++m_updateErrorSteps;
        struct Kind { JPH::EPhysicsUpdateError bit; const char* what; };
        static const Kind kKinds[] = {
            {JPH::EPhysicsUpdateError::ManifoldCacheFull,      "manifold cache full: too many contacts"},
            {JPH::EPhysicsUpdateError::BodyPairCacheFull,      "body pair cache full: too many touching bodies"},
            {JPH::EPhysicsUpdateError::ContactConstraintsFull, "contact constraint buffer full"},
        };
        for (const Kind& k : kKinds)
            if (((uint32_t)err & (uint32_t)k.bit) && !((uint32_t)m_reportedErrors & (uint32_t)k.bit)) {
                m_reportedErrors = m_reportedErrors | k.bit;
                LOG_ERROR("Physics", "%s; this step's contacts beyond it were DROPPED. The world grows "
                          "for the next step (WO-050) unless it is at its ceiling (%d bodies)",
                          k.what, (int)m_entityToBody.size());
            }
    }
    JPH::EPhysicsUpdateError m_reportedErrors = JPH::EPhysicsUpdateError::None;
    uint64_t                 m_updateErrorSteps = 0;

    void flushCollisionEvents(flecs::world& ecs) {
        std::vector<CollisionPair> local;
        { std::lock_guard lock(m_collisionMutex); local = std::move(m_pendingCollisions); }

        // ── SORT: contacts arrive in THREAD-ARRIVAL order ───────────────────
        // OnContactAdded/OnContactRemoved run on Jolt's worker threads and push
        // under m_collisionMutex, so `local`'s order is a race — and that is
        // not an internal detail: it becomes the order of
        // CollisionEvents::entered and ::exited, which scripts iterate, so two
        // identical runs dispatched gameplay callbacks in different orders.
        // tests/determinism_gate_test.cpp reported it as tier=physics A/A'
        // diverging on CollisionEvents (BUG-0054).
        //
        // Sorted HERE, at the source, and deliberately NOT in the hasher: a
        // defensively-sorting digest would have hidden this while gameplay
        // still observed it.
        //
        // The key normalises the pair (min, max) so a contact reported as (a,b)
        // in one run and (b,a) in another lands in the same place, then breaks
        // ties on the enter flag and the raw first id so the order is total.
        std::sort(local.begin(), local.end(),
            [](const CollisionPair& x, const CollisionPair& y) {
                const uint32_t xa = x.a.GetIndexAndSequenceNumber();
                const uint32_t xb = x.b.GetIndexAndSequenceNumber();
                const uint32_t ya = y.a.GetIndexAndSequenceNumber();
                const uint32_t yb = y.b.GetIndexAndSequenceNumber();
                const uint32_t xlo = std::min(xa, xb), xhi = std::max(xa, xb);
                const uint32_t ylo = std::min(ya, yb), yhi = std::max(ya, yb);
                if (xlo != ylo) return xlo < ylo;
                if (xhi != yhi) return xhi < yhi;
                if (x.enter != y.enter) return x.enter < y.enter;
                return xa < ya;
            });

        // ── Publish, with no structural change per tick (WO-048) ────────────
        // A body keeps its CollisionEvents once it has had a contact, and each
        // tick its lists are CLEARED IN PLACE and refilled. This used to set a
        // fresh component on every body with an event and REMOVE it from every
        // other: in flecs each add and remove moves the entity to another
        // archetype table (a copy of all its components, plus an allocation for
        // the vectors), and bodies jostling in a pile gain and lose contacts
        // tick after tick. sim_profile measured Sim.post at 9 us for 1 000
        // bodies and 443 us for 2 000: the one phase growing faster than the
        // world. Scripts never read the component's PRESENCE, only its lists
        // (LuaScriptPlugin::onPostPhysics; no kit reads it at all), so an empty
        // list is exactly what "no event this tick" always meant to them.
        auto collisionQ = ecs.query_builder<CollisionEvents>().build();
        collisionQ.each([](CollisionEvents& ce) { ce.entered.clear(); ce.exited.clear(); });

        // Resolve every pair to entities, in the sorted order above.
        struct Hit { flecs::entity_t self, other; bool enter; };
        std::vector<Hit> hits;
        hits.reserve(local.size() * 2);
        std::set<std::pair<flecs::entity_t, flecs::entity_t>> readded;
        for (auto& p : local) {
            auto i1 = m_bodyToEntity.find(p.a);
            auto i2 = m_bodyToEntity.find(p.b);
            if (i1==m_bodyToEntity.end()||i2==m_bodyToEntity.end()) continue;
            const auto key = std::minmax(i1->second, i2->second);
            if (p.enter) {
                // A rebuilt world re-reports contacts that never ended (WO-050).
                if (m_suppressReadds && m_touchingAtRebuild.count(key) && m_touching.count(key)
                    && readded.insert(key).second)
                    continue;
                m_touching.insert(key);
            } else {
                m_touching.erase(key);
            }
            hits.push_back({i1->second, i2->second, p.enter});
            hits.push_back({i2->second, i1->second, p.enter});
        }
        // After a rebuild, once a step has run on the new world: a pair that
        // was touching and was NOT re-reported came apart across the rebuild,
        // so its end is reported here, in pair order (deterministic).
        if (m_suppressReadds && m_stepsSinceRebuild > 0) {
            for (const auto& key : m_touchingAtRebuild) {
                if (readded.count(key) || !m_touching.count(key)) continue;
                m_touching.erase(key);
                hits.push_back({key.first, key.second, false});
                hits.push_back({key.second, key.first, false});
            }
            m_touchingAtRebuild.clear();
            m_suppressReadds = false;
        }

        // A body's FIRST contact gives it the component: the one structural
        // change, made once per body, in entity-id order so the command
        // sequence is deterministic. Deferred and flushed before the fill, so
        // every pointer below is taken after the last table move.
        std::vector<flecs::entity_t> newcomers;
        for (const Hit& h : hits) {
            flecs::entity e = ecs.entity(h.self);
            if (e.is_alive() && !e.has<CollisionEvents>()) newcomers.push_back(h.self);
        }
        if (!newcomers.empty()) {
            std::sort(newcomers.begin(), newcomers.end());
            newcomers.erase(std::unique(newcomers.begin(), newcomers.end()), newcomers.end());
            ecs.defer_begin();
            for (flecs::entity_t id : newcomers) ecs.entity(id).add<CollisionEvents>();
            ecs.defer_end();
        }

        // Fill: each body's events in the same sorted order the per-entity map
        // used to produce, so scripts see the same sequence (BUG-0054).
        for (const Hit& h : hits) {
            flecs::entity e = ecs.entity(h.self);
            if (!e.is_alive()) continue;
            if (CollisionEvents* ce = e.try_get_mut<CollisionEvents>())
                (h.enter ? ce->entered : ce->exited).push_back(h.other);
        }
    }

    // ── Two spawns that are REFUSED, loudly, rather than half-working ───────
    //
    // A PHYSICS BODY INSIDE A HIERARCHY. The body lives at world root and the
    // write-back converts its pose back under the parent every step, so while
    // the parent is still the ancestor chain is merely wasteful — but the
    // moment the parent MOVES, the child's world pose is decided by two things
    // at once: the parent's transform and the body's own simulation. They
    // disagree, silently and continuously, and nothing in the engine can see
    // it: the authority watcher observes local writes, not the world-pose
    // change a parent induces. That is the one rule the previous draft admitted
    // it could not enforce.
    //
    // So it is not a rule, it is a refusal: the body is not created, the entity
    // stays gameplay-owned and moves with its parent like any other child. That
    // IS checkable, and it removes the desync class entirely rather than
    // documenting it. Attachment belongs to a CONSTRAINT, which is future work;
    // until constraints exist this is a loud limitation instead of a quiet
    // corruption.
    //
    // A CHOICE, NOT PRIOR ART. An earlier version of this comment called it
    // "what AAA engines do". That was an unverified appeal, and a 2026-09-12
    // audit notes Godot allows a rigid body under a parent — so engines do not
    // agree, and the justification is only the one above: refusal is checkable
    // and the alternative is a silent, continuous disagreement.
    bool refuseSpawn(flecs::entity e, const char* what) {
        flecs::entity par = e.target(flecs::ChildOf);
        if (par && par.is_alive() && par.has<Transform>()) {
            if (m_warnedSpawn.insert(e.id()).second)
                LOG_WARN("Physics", "%s NOT created for entity %llu: it is a "
                         "child of %llu. A simulated body must live at world "
                         "root — while parented, its pose would be decided by "
                         "the parent and by physics at the same time, with no "
                         "way to detect the disagreement. Unparent it, or "
                         "leave it gameplay-owned.",
                         what, (unsigned long long)e.id(),
                         (unsigned long long)par.id());
            return true;
        }
        return false;
    }

    void spawnBody(flecs::entity e, const Transform& t, const RigidBody& rb) {
        if (refuseSpawn(e, "RigidBody")) return;
        // BOTH COMPONENTS: the character controller wins. Nothing prevented
        // this before and both write-backs would fight over one Transform,
        // every step, with the winner decided by query order. The controller
        // wins because it is the more specific statement of intent — an entity
        // with a CharacterController is a character, and the RigidBody on it is
        // almost always a leftover.
        if (e.has<CharacterController>()) {
            if (m_warnedSpawn.insert(e.id()).second)
                LOG_WARN("Physics", "entity %llu has BOTH a RigidBody and a "
                         "CharacterController; the body is refused and the "
                         "controller owns it. Two write-backs over one "
                         "Transform would fight in query order.",
                         (unsigned long long)e.id());
            return;
        }
        // Apply entity scale to shape dimensions so physics matches visual size.
        // Without this, a plane scaled (10,1,10) would have a 1x1x1 collision box.
        const float sx = std::max(t.scale.x, 0.001f);
        const float sy = std::max(t.scale.y, 0.001f);
        const float sz = std::max(t.scale.z, 0.001f);
        const float maxS = std::max({sx, sy, sz});

        JPH::ShapeRefC shape;
        switch (rb.shape) {
        case PhysicsShape::Sphere:
            shape = JPH::SphereShapeSettings(rb.radius * maxS).Create().Get();
            break;
        case PhysicsShape::Capsule:
            shape = JPH::CapsuleShapeSettings(
                rb.halfHeight * sy, rb.radius * std::max(sx, sz)).Create().Get();
            break;
        default: // Box
            shape = JPH::BoxShapeSettings(
                JPH::Vec3(rb.halfExtent.x * sx,
                          rb.halfExtent.y * sy,
                          rb.halfExtent.z * sz)).Create().Get();
            break;
        }

        JPH::EMotionType motionType;
        JPH::ObjectLayer layer;
        switch (rb.bodyType) {
        case PhysicsBodyType::Static:
            motionType = JPH::EMotionType::Static;
            layer      = PhysLayers::STATIC; break;
        case PhysicsBodyType::Kinematic:
            motionType = JPH::EMotionType::Kinematic;
            layer      = PhysLayers::DYNAMIC; break;
        default:
            motionType = JPH::EMotionType::Dynamic;
            layer      = PhysLayers::DYNAMIC; break;
        }

        // Use world transform — local t is relative to parent if parented
        float wm[16]; getWorldMatrix(e, wm);
        bx::Vec3       wp  = {wm[12], wm[13], wm[14]};
        bx::Quaternion wr  = quatFromMatrix(wm);
        JPH::BodyCreationSettings settings(
            shape,
            JPH::RVec3(wp.x, wp.y, wp.z),
            JPH::Quat(wr.x, wr.y, wr.z, wr.w),
            motionType, layer
        );
        settings.mRestitution   = rb.restitution;
        settings.mFriction      = rb.friction;
        settings.mGravityFactor =
            (motionType == JPH::EMotionType::Dynamic && rb.useGravity) ? 1.0f : 0.0f;
        if (motionType == JPH::EMotionType::Dynamic) {
            settings.mOverrideMassProperties =
                JPH::EOverrideMassProperties::CalculateInertia;
            settings.mMassPropertiesOverride.mMass = rb.mass;
        }

        // Created or grown on demand, before the body could overflow anything.
        ensureWorld((uint32_t)m_entityToBody.size() + 1,
                    m_movable + (uint32_t)m_characters.size()
                              + (motionType != JPH::EMotionType::Static ? 1u : 0u));
        JPH::BodyID bid = m_physics->GetBodyInterface().CreateAndAddBody(
            settings,
            motionType == JPH::EMotionType::Static
                ? JPH::EActivation::DontActivate
                : JPH::EActivation::Activate);

        if (!bid.IsInvalid()) {
            m_entityToBody[e.id()] = bid;
            m_bodyToEntity[bid]    = e.id();
            if (motionType != JPH::EMotionType::Static) ++m_movable;
        } else {
            LOG_WARN("Physics", "Body creation failed for entity %llu", (uint64_t)e.id());
        }
    }

    void spawnCharacter(flecs::entity e, const Transform&, const CharacterController& cc) {
        if (refuseSpawn(e, "CharacterController")) return;
        float radius  = std::max(0.05f, cc.radius);
        float halfCyl = std::max(0.0f, cc.height * 0.5f - radius);
        JPH::ShapeRefC capsule = JPH::CapsuleShapeSettings(halfCyl, radius).Create().Get();
        JPH::ShapeRefC shape = JPH::RotatedTranslatedShapeSettings(
            JPH::Vec3(0, cc.height * 0.5f, 0), JPH::Quat::sIdentity(), capsule).Create().Get();

        float wm[16]; getWorldMatrix(e, wm);
        ensureWorld(std::max<uint32_t>(1, (uint32_t)m_entityToBody.size()),
                    m_movable + (uint32_t)m_characters.size() + 1);
        // Kept (in CharState) so a rebuild can re-create the character.
        JPH::Ref<JPH::CharacterVirtualSettings> settingsRef = new JPH::CharacterVirtualSettings();
        JPH::CharacterVirtualSettings& settings = *settingsRef;
        settings.mShape         = shape;
        settings.mMaxSlopeAngle = JPH::DegreesToRadians(cc.maxSlopeDeg);
        settings.mMass          = cc.mass;

        // The entity's transform is the RENDER origin; the character reference
        // is the FEET, footOffset below it (so a model whose origin isn't at
        // the feet spawns with its feet on the ground, not floating/sunk).
        JPH::Ref<JPH::CharacterVirtual> ch = new JPH::CharacterVirtual(
            &settings, JPH::RVec3(wm[12], wm[13] - cc.footOffset, wm[14]),
            JPH::Quat::sIdentity(), m_physics.get());

        m_characters[e.id()] = ch;
        CharState st; st.gravityScale = cc.gravityScale; st.stepHeight = cc.stepHeight;
        st.settings = settingsRef;
        m_charState[e.id()] = st;
    }

    void updateCharacters(float dt) {
        if (m_characters.empty()) return;
        JPH::Vec3 gravity = m_physics->GetGravity();
        JPH::DefaultBroadPhaseLayerFilter bpFilter =
            m_physics->GetDefaultBroadPhaseLayerFilter(PhysLayers::DYNAMIC);
        JPH::DefaultObjectLayerFilter objFilter =
            m_physics->GetDefaultLayerFilter(PhysLayers::DYNAMIC);
        JPH::BodyFilter  bodyFilter;
        JPH::ShapeFilter shapeFilter;

        for (auto& [eid, ch] : m_characters) {
            CharState& st = m_charState[eid];
            bool grounded = ch->GetGroundState() == JPH::CharacterBase::EGroundState::OnGround;
            if (grounded && st.vertVel < 0.0f) st.vertVel = 0.0f;
            st.vertVel += gravity.GetY() * st.gravityScale * dt;

            ch->SetLinearVelocity(st.desiredHoriz + JPH::Vec3(0, st.vertVel, 0));

            JPH::CharacterVirtual::ExtendedUpdateSettings up;
            up.mWalkStairsStepUp = JPH::Vec3(0, st.stepHeight, 0);
            ch->ExtendedUpdate(dt, gravity * st.gravityScale, up,
                bpFilter, objFilter, bodyFilter, shapeFilter, *m_tempAllocator);

            st.grounded = ch->GetGroundState() == JPH::CharacterBase::EGroundState::OnGround;
        }
    }

    void writeBackCharacters(flecs::world& ecs) {
        // A MARKED write (WO-072): a character is reported only when its
        // position moved. CharacterController's `grounded` is not reported:
        // nothing that keeps a copy of the world reads it.
        const changes::Marks<Transform> marks(ecs);
        ecs.query_builder<Transform, CharacterController>().build()
            .each([&](flecs::entity e, Transform& t, CharacterController& cc) {
                auto it = m_characters.find(e.id());
                if (it == m_characters.end()) return;
                const bx::Vec3 was = t.position;
                JPH::RVec3 p = it->second->GetPosition();
                // Lift the render origin back above the feet by footOffset.
                const float rx = (float)p.GetX();
                const float ry = (float)p.GetY() + cc.footOffset;
                const float rz = (float)p.GetZ();
                flecs::entity par = e.target(flecs::ChildOf);
                if (par && par.is_alive() && par.has<Transform>()) {
                    float world[16]; bx::mtxIdentity(world);
                    world[12]=rx; world[13]=ry; world[14]=rz;
                    float parentWorld[16]; getWorldMatrix(par, parentWorld);
                    float local[16];
                    // Clamps a singular parent instead of silently inverting to
                    // identity, which moved the child by the parent's whole
                    // pose. See core/transform_utils.h.
                    worldToLocalMatrix(local, world, parentWorld);
                    t.position = {local[12], local[13], local[14]};
                } else {
                    t.position = {rx, ry, rz};
                }
                auto sit = m_charState.find(e.id());
                cc.grounded = (sit != m_charState.end()) && sit->second.grounded;
                if (marks.on() && std::memcmp(&was, &t.position, sizeof was) != 0)
                    marks.entity(e.id());
            });
    }

    // ── ECS -> physics, for the two things physics does NOT own ─────────────
    //
    // BUG-0058 — A KINEMATIC BODY COULD NOT BE MOVED AT ALL. Its Jolt pose is
    // authoritative and nothing ever drove it: no MoveKinematic, no
    // SetPositionAndRotation, nowhere in the tree. Meanwhile
    // writeBackTransforms copies that unmoving pose back onto Transform every
    // step, so a gameplay write was not merely ignored — it was erased.
    // Moving platforms, lifts, doors and swinging hazards were all unbuildable,
    // silently. Kinematic is now DRIVEN BY THE ECS TRANSFORM, which is the
    // natural reading: gameplay says where the platform should be, physics
    // carries it there with a real velocity so dynamic bodies riding it are
    // pushed correctly. Setting the pose directly would teleport it and drop
    // that velocity, which is why this is MoveKinematic and not SetPosition.
    //
    // BUG-0059 — A CHARACTER'S COLLISION SHAPE NEVER ROTATED. CharacterVirtual
    // holds its own mRotation (CharacterVirtual.h:621) feeding GetWorldTransform,
    // GetTransformedShape and the shape offset; spawnCharacter passed
    // Quat::sIdentity() and nothing in the engine has ever called SetRotation.
    // The visual turned and the capsule did not. Rotation stays GAMEPLAY-owned;
    // it is pushed in, never read back, so no kit changes.
    //
    // ── ONLY THE TURN ABOUT `up` IS PUSHED, and the first fix got this wrong ──
    // The first version of this fix pushed the FULL rotation, and a character
    // body is not supposed to follow all of it. A CharacterVirtual is upright by
    // design — it has its own up axis (CharacterBase::mUp) that slope limits and
    // ground detection are measured against — and pitch and roll belong to the
    // CAMERA, not the body. The FPS kit writes full yaw+pitch into its player's
    // Transform.rotation, so the full push tilted the player's capsule whenever
    // the player looked up: the capsule is offset (0, height/2, 0) from the
    // feet, so its top swung sideways by sin(pitch) * height/2 — on the order of
    // 0.8 m at the pitch limit, which is the head clipping through walls and
    // ceilings. That shipped on the branch that fixed BUG-0059, as a regression
    // in the one real game using a character.
    //
    // So the rotation is split into the part AROUND the controller's up axis
    // (kept) and everything else (discarded) — the standard swing-twist split,
    // taken against GetUp() rather than a hard-coded world Y, so a game that
    // re-orients a character's up (wall-walking, a ship's interior) still gets
    // the right answer.
    static bool twistAbout(JPH::QuatArg q, JPH::Vec3Arg axis, JPH::Quat& out) {
        const JPH::Vec3 p = axis * q.GetXYZ().Dot(axis);
        const JPH::Vec4 t(p.GetX(), p.GetY(), p.GetZ(), q.GetW());
        const float len = t.Length();
        // No twist is defined for a rotation of exactly 180 degrees about an
        // axis perpendicular to `up` — upside down. The caller keeps the
        // previous heading rather than snapping the character to identity.
        if (len < 1e-6f) return false;
        out = JPH::Quat(t / len);
        return true;
    }

    void pushEcsToPhysics(flecs::world& ecs) {
        auto& bi = m_physics->GetBodyInterface();
        m_bodySyncQ.each([&](flecs::entity e, const Transform&,
                             const RigidBody& rb) {
            if (rb.bodyType != PhysicsBodyType::Kinematic) return;
            auto it = m_entityToBody.find(e.id());
            if (it == m_entityToBody.end()) return;
            // The WORLD pose: Transform is local, and the body lives at world
            // root — the same conversion spawnBody does when it creates it.
            float wm[16]; getWorldMatrix(e, wm);
            const bx::Quaternion wr = quatFromMatrix(wm);
            bi.MoveKinematic(it->second,
                             JPH::RVec3(wm[12], wm[13], wm[14]),
                             JPH::Quat(wr.x, wr.y, wr.z, wr.w), kFixedDt);
        });

        m_charSyncQ.each([&](flecs::entity e, const Transform&,
                             const CharacterController&) {
            auto it = m_characters.find(e.id());
            if (it == m_characters.end()) return;
            float wm[16]; getWorldMatrix(e, wm);
            const bx::Quaternion wr = quatFromMatrix(wm);
            JPH::Quat heading;
            if (twistAbout(JPH::Quat(wr.x, wr.y, wr.z, wr.w),
                           it->second->GetUp(), heading))
                it->second->SetRotation(heading);
        });
    }

    void writeBackTransforms(flecs::world& ecs) {
        auto& bi = m_physics->GetBodyInterface();
        // ── A MARKED WRITE (WO-072) ────────────────────────────────────────
        // Every dynamic body's pose is written back every step, but only the
        // ones that MOVED are reported to the change stream. A sleeping body's
        // pose does not move, so a scene of resting boxes reports nothing and
        // the renderer re-uploads nothing. Every body is still written, as
        // before: a sleeping child's local pose depends on its parent, which
        // may move. Off, and free, when nothing subscribes to Transform.
        const changes::Marks<Transform> marks(ecs);
        ecs.query_builder<Transform, const RigidBody>().build()
            .each([&](flecs::entity e, Transform& t, const RigidBody& rb) {
                // ── ONLY DYNAMIC BODIES ARE WRITTEN BACK ───────────────────
                // Static never moves. KINEMATIC is now GAMEPLAY-OWNED — it is
                // driven from the ECS in pushEcsToPhysics — and writing the
                // resulting pose back would be a round trip through a velocity
                // integration that does not land exactly on its target, so the
                // Transform gameplay just set would drift by a few ULPs every
                // step. Physics owns a body's pose exactly when physics decides
                // it, which for a kinematic body it does not.
                if (rb.bodyType != PhysicsBodyType::Dynamic) return;
                auto it = m_entityToBody.find(e.id());
                if (it == m_entityToBody.end()) return;
                const Transform was = t;
                JPH::Vec3 p = bi.GetPosition(it->second);
                JPH::Quat q = bi.GetRotation(it->second);
                // Jolt returns a WORLD pose, but Transform is LOCAL and
                // rendering re-applies the parent via getWorldMatrix. For a
                // parented body, convert world -> local so the parent is not
                // applied twice (which caused drift/jumps).
                flecs::entity par = e.target(flecs::ChildOf);
                if (par && par.is_alive() && par.has<Transform>()) {
                    float world[16];
                    bx::mtxFromQuaternion(world, bx::Quaternion{q.GetX(),q.GetY(),q.GetZ(),q.GetW()});
                    world[12]=p.GetX(); world[13]=p.GetY(); world[14]=p.GetZ();
                    float parentWorld[16]; getWorldMatrix(par, parentWorld);
                    bx::Vec3 lp{0,0,0}; bx::Quaternion lr{0,0,0,1};
                    // nullptr scale: the authored local scale is kept, not the
                    // one derived from a matrix physics never scaled.
                    worldToLocalPose(lp, lr, nullptr, world, parentWorld);
                    t.position = lp; t.rotation = lr;
                } else {
                    t.position = {p.GetX(), p.GetY(), p.GetZ()};
                    t.rotation = {q.GetX(), q.GetY(), q.GetZ(), q.GetW()};
                }
                if (marks.on() && (std::memcmp(&was.position, &t.position, sizeof t.position) != 0
                                || std::memcmp(&was.rotation, &t.rotation, sizeof t.rotation) != 0))
                    marks.entity(e.id());
            });
    }
};
