#pragma once
// ── PhysicsPlugin — the engine's side of EnginePhysicsProviderV1 ────────────
// DR-0038; WO-074. The provider simulates and never sees the world. This keeps
// the sync with the ECS, once, for every physics provider:
//   * which entities have bodies and characters: spawned at Play and when
//     gameplay clones them mid-play, removed when the entity dies;
//   * the two spawns refused, loudly (a body inside a hierarchy; a RigidBody
//     beside a CharacterController);
//   * per frame, the kinematic targets and character headings in, the
//     substeps, then the dynamic bodies' and characters' poses back as MARKED
//     writes (WO-072), so a sleeping pile reports nothing;
//   * the world's contact stream and each body's CollisionEvents view into
//     it (WO-052), without archetype churn (WO-048), in a deterministic order
//     (BUG-0054);
//   * the scripts' physics verbs (IPhysicsService), published as
//     PhysicsServiceRef at Play.
// No provider header beyond engine_physics_provider.h, and no Jolt.
#include <algorithm>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <engine/engine_physics_provider.h>

#include "components/change_stream.h"          // marked writes (WO-072)
#include "components/character_controller.h"
#include "components/character_state.h"
#include "components/collision_events.h"
#include "components/mesh_renderer.h"
#include "components/rigid_body.h"
#include "components/transform_hierarchy.h"
#include "core/debug_draw.h"                   // the engine's line collector, not a renderer's
#include "core/logger.h"
#include "core/transform.h"
#include "core/transform_utils.h"
#include "components/contact_stream.h"
#include "physics/physics_host_services.h"
#include "runtime/plugin.h"
#include "runtime/provider_registry.h"         // ProviderContext (WO-087)
#include "runtime/scripting/script_services.h"

class PhysicsPlugin : public IEnginePlugin, public IPhysicsService {
public:
    // `provider` is a static table that outlives the plugin.
    PhysicsPlugin(const EnginePhysicsProviderV1* provider, const char* version)
        : m_t(provider), m_version(version) {}
    PhysicsPlugin(const EnginePhysicsProviderV1* provider, const char* version,
                  const providers::ProviderContext& c)
        : m_t(provider), m_version(version), m_debugDraw(c.debugDraw), m_meshBounds(c.meshBounds) {}
    ~PhysicsPlugin() override { endWorld(); releaseKeepAlive(); }

    const char* name()    const override { return "Physics"; }
    const char* version() const override { return m_version; }

    // Body bounds as debug lines, each frame, into the ENGINE's collector:
    // green awake, grey asleep (provider-abi.md rule 9).
    void setDrawBodies(bool on) { m_drawBodies = on; }
    bool drawBodies() const { return m_drawBodies; }

    static constexpr float kFixedDt = 1.0f / 60.0f;
    static constexpr float fixedTimestep() { return kFixedDt; }

    // ── Lifecycle ──────────────────────────────────────────────────────────
    void onAttach(RuntimeContext&) override {
        // One instance for as long as the plugin is attached, holding the
        // provider's process-wide setup (Jolt's factory and types) across
        // Plays; each Play makes its own world beside it.
        if (!m_keepAlive) {
            const EnginePhysicsDesc d = desc(0, 0);
            if (m_t->create(&d, &m_host, &m_keepAlive) != ENGINE_PHYSICS_OK) m_keepAlive = nullptr;
        }
        LOG_SUCCESS("Physics", "%s provider attached", m_t->name);
    }
    void onDetach() override {
        endWorld();
        releaseKeepAlive();
        LOG_INFO("Physics", "%s provider detached", m_t->name);
    }

    void onSimulationStart(flecs::world& ecs) override {
        m_simRunning = true;
        m_tick = 0;
        m_stepContacts.clear();
        m_wroteLast.clear();
        ecs.set<PhysicsServiceRef>({this});   // publish to the script backend
        ecs.set<ContactStream>({});           // empty until the first contact
        // A Play stopped on a step with contacts left counts behind, which the
        // first flush would not zero: it zeroes only what IT wrote. Once a
        // Play, not each step.
        ecs.query_builder<CollisionEvents>().build().each([](CollisionEvents& ce) { ce = CollisionEvents{}; });
        ecs.query_builder<CharacterState>().build().each([](CharacterState& cs) { cs = CharacterState{}; });

        // The provider is told what the scene holds, so it can size its world
        // once; it allocates nothing until the first body.
        uint32_t n = 0, movable = 0;
        ecs.query_builder<const RigidBody>().build().each([&](const RigidBody& rb) {
            ++n;
            if (rb.bodyType != PhysicsBodyType::Static) ++movable;
        });
        ecs.query_builder<const CharacterController>().build().each([&](const CharacterController&) { ++n; ++movable; });
        const EnginePhysicsDesc d = desc(n, movable);
        if (m_t->create(&d, &m_host, &m_w) != ENGINE_PHYSICS_OK) {
            LOG_ERROR("Physics", "the %s provider could not create a world: no physics this Play", m_t->name);
            m_w = nullptr;
        }

        ecs.query_builder<const Transform, const RigidBody>().build()
            .each([this](flecs::entity e, const Transform& t, const RigidBody& rb) { spawnBody(e, t, rb); });
        ecs.query_builder<const Transform, const CharacterController>().build()
            .each([this](flecs::entity e, const Transform& t, const CharacterController& cc) { spawnCharacter(e, t, cc); });

        // Cached for the per-step write-backs: building one each step was 12 % of
        // The Last Rotor's physics step (Instruments, 2026-12-06).
        m_bodyBackQ = ecs.query_builder<Transform, const RigidBody>().cached().build();   // every step: cached (world_query_cache.h)
        m_charBackQ = ecs.query_builder<Transform, const CharacterController, CharacterState*>().cached().build();
        subscribeOnContent(ecs);
        LOG_SUCCESS("Physics", "Simulation start — %d bodies%s", (int)m_bodies.size(),
                    m_hasContent ? "" : " (no physics content: nothing allocated)");
    }

    void onSimulationStop() override {
        m_simRunning = false;
        m_stepContacts.clear();
        m_wroteLast.clear();
        endWorld();
        m_bodyBackQ = {};   // queries must die before their world
        m_charBackQ = {};
        if (changes::Streams* st = m_streamWorld ? changes::Streams::of(m_streamWorld) : nullptr;
            st && st->epoch() == m_streamEpoch)
            for (changes::StreamId id : {m_rbStream, m_ccStream, m_tfStream}) if (id) st->unsubscribe(id);
        m_rbStream = m_ccStream = m_tfStream = 0;
        m_streamWorld = nullptr;
        m_retry.clear();
        LOG_INFO("Physics", "Simulation stop");
    }

    // ── The step ──────────────────────────────────────────────────────────
    void onPhysicsStep(flecs::world& ecs, float dt) override {
        if (m_simRunning) ++m_tick;   // the runtime's step count: one call a step
        if (!m_simRunning || !m_w) return;
        syncRuntimeBodies(ecs);   // entities cloned or destroyed DURING play
        if (!m_hasContent) { m_accumulator = 0.0f; return; }   // still no content
        m_accumulator += dt;
        // ECS -> physics. Kinematic targets are kept by the provider until
        // changed, so writing them once a frame drives every substep (BUG-0058).
        pushEcsToPhysics(ecs);
        int steps = 0;
        while (m_accumulator >= kFixedDt && steps < 4) {
            m_t->step(m_w, kFixedDt);
            readStepContacts((uint32_t)steps);   // after EACH step: their order is the steps'
            m_accumulator -= kFixedDt;
            ++steps;
        }
        // Back every call, a frame with no full substep included, as before
        // the seam: physics owns a dynamic body's pose, and a gameplay write
        // to it does not survive a frame (BUG-0057).
        writeBackTransforms(ecs);
        writeBackCharacters(ecs);
    }

    // Post-step: this step's contacts as the ContactStream and the bodies'
    // CollisionEvents. Runs before LuaScriptPlugin::onPostPhysics (Physics is
    // registered first), so scripts read a fresh, complete set.
    void onPostPhysics(flecs::world& ecs) override {
        if (!m_w || !m_hasContent) return;
        flushCollisionEvents(ecs);
    }

    void onFrame(flecs::world&, float) override {
        if (!m_drawBodies || !m_debugDraw || !m_w) return;
        EnginePhysicsBounds rows[256];
        for (uint32_t n; (n = m_t->readBounds(m_w, rows, 256, sizeof rows[0])) > 0;) {
            for (uint32_t i = 0; i < n; ++i) {
                const EnginePhysicsBounds& b = rows[i];
                m_debugDraw->box({(b.min[0] + b.max[0]) * 0.5f, (b.min[1] + b.max[1]) * 0.5f, (b.min[2] + b.max[2]) * 0.5f},
                                 {(b.max[0] - b.min[0]) * 0.5f, (b.max[1] - b.min[1]) * 0.5f, (b.max[2] - b.min[2]) * 0.5f},
                                 (b.flags & ENGINE_PHYSICS_STATE_F_ACTIVE) ? dbg::packRGBA(0.2f, 1.0f, 0.3f)
                                                                         : dbg::packRGBA(0.5f, 0.5f, 0.5f));
            }
            if (n < 256) break;
        }
    }

    // ── Stats (UI-free: the editor's Plugins panel reads these) ──────────────
    bool simulationActive() const { return m_simRunning; }
    int bodyCount() const { return (int)m_bodies.size(); }
    // Steps whose update dropped contacts at a full cache.
    uint64_t updateErrorSteps() const { return stats().overflowSteps; }
    EnginePhysicsStats stats() const {
        EnginePhysicsStats s{};
        s.structSize = sizeof s;
        if (m_w) m_t->getStats(m_w, &s);
        return s;
    }
    const EnginePhysicsProviderV1* provider() const { return m_t; }

    // ── IPhysicsService (scripts reach these through ScriptHost) ───────────
    void applyImpulse(flecs::world&, flecs::entity_t e, float x, float y, float z) override {
        EnginePhysicsBodyWrite w{};
        if (!bodyRow(e, ENGINE_PHYSICS_WRITE_ADD_IMPULSE, w)) return;
        w.vector[0] = x; w.vector[1] = y; w.vector[2] = z;
        m_t->writeBodies(m_w, &w, 1, sizeof w);
    }
    void setVelocity(flecs::world&, flecs::entity_t e, float x, float y, float z) override {
        EnginePhysicsBodyWrite w{};
        if (!bodyRow(e, ENGINE_PHYSICS_WRITE_SET_VELOCITY, w)) return;
        w.vector[0] = x; w.vector[1] = y; w.vector[2] = z;
        m_t->writeBodies(m_w, &w, 1, sizeof w);
    }
    bool getVelocity(flecs::world&, flecs::entity_t e, float& x, float& y, float& z) override {
        auto it = m_bodies.find(e);
        if (!m_w || it == m_bodies.end()) return false;
        EnginePhysicsBodyState s{};
        m_t->getBodyState(m_w, &it->second, 1, &s, sizeof s);
        if (!s.body) return false;
        x = s.linearVelocity[0]; y = s.linearVelocity[1]; z = s.linearVelocity[2];
        return true;
    }
    RaycastHit raycast(float ox, float oy, float oz, float dx, float dy, float dz, float maxDist) override {
        RaycastHit out;
        if (!m_w) return out;
        EnginePhysicsRay r{{ox, oy, oz}, {dx, dy, dz}, maxDist};
        EnginePhysicsRayHit h{};
        if (m_t->raycast(m_w, &r, 1, sizeof r, &h, sizeof h) != ENGINE_PHYSICS_OK || (!h.body && !h.character)) return out;
        out.hit = true;
        out.entity = h.userId;
        out.distance = h.distance;
        std::memcpy(out.point, h.point, sizeof out.point);
        std::memcpy(out.normal, h.normal, sizeof out.normal);
        return out;
    }

    // ── Teleport (BUG-0057's answer) ──────────────────────────────────────
    // Moves the PROVIDER's pose only; the caller updates Transform and the
    // interpolation history, which are ECS state this plugin must not be the
    // second writer of. Velocity is cleared: momentum carried across a teleport
    // is a bug, and a fall in progress must not resume at the destination.
    bool teleport(flecs::world& w, flecs::entity_t e, float x, float y, float z, const float* q) override {
        if (!m_w) return false;
        if (auto ch = m_chars.find(e); ch != m_chars.end()) {
            // The character's reference point is the FEET, footOffset below
            // the render origin: the conversion spawnCharacter makes.
            float foot = 0.0f;
            if (const CharacterController* cc = w.entity(e).try_get<CharacterController>()) foot = cc->footOffset;
            EnginePhysicsCharacterWrite cw{};
            cw.character = ch->second;
            cw.op = ENGINE_PHYSICS_CHAR_TELEPORT;
            cw.vector[0] = x; cw.vector[1] = y - foot; cw.vector[2] = z;
            return m_t->writeCharacters(m_w, &cw, 1, sizeof cw) == ENGINE_PHYSICS_OK;
        }
        auto it = m_bodies.find(e);
        if (it == m_bodies.end()) return false;
        EnginePhysicsBodyWrite bw{};
        bw.body = it->second;
        bw.op = ENGINE_PHYSICS_WRITE_TELEPORT;
        bw.position[0] = x; bw.position[1] = y; bw.position[2] = z;
        if (q) {
            std::memcpy(bw.rotation, q, sizeof bw.rotation);
        } else {
            EnginePhysicsBodyState s{};
            m_t->getBodyState(m_w, &it->second, 1, &s, sizeof s);
            std::memcpy(bw.rotation, s.rotation, sizeof bw.rotation);
        }
        return m_t->writeBodies(m_w, &bw, 1, sizeof bw) == ENGINE_PHYSICS_OK;
    }

    // ── Character controller (scripts -> ScriptHost -> here) ───────────────
    void charMove(flecs::world&, flecs::entity_t e, float vx, float vz) override {
        EnginePhysicsCharacterWrite cw{};
        if (!charRow(e, ENGINE_PHYSICS_CHAR_SET_MOVE, cw)) return;
        cw.vector[0] = vx; cw.vector[2] = vz;
        m_t->writeCharacters(m_w, &cw, 1, sizeof cw);
    }
    void charJump(flecs::world&, flecs::entity_t e, float speed) override {
        EnginePhysicsCharacterWrite cw{};
        if (!charRow(e, ENGINE_PHYSICS_CHAR_JUMP, cw)) return;
        cw.vector[1] = speed;
        m_t->writeCharacters(m_w, &cw, 1, sizeof cw);
    }
    bool charIsGrounded(flecs::world&, flecs::entity_t e) override {
        auto it = m_charState.find(e);
        return it != m_charState.end() && (it->second.flags & ENGINE_PHYSICS_CHAR_F_GROUNDED);
    }

    // Diagnostic: the rotation the provider's character ACTUALLY holds, the
    // only way to see BUG-0059 from outside (a centred capsule turned or not
    // collides the same). As of the last step; false without a character.
    bool characterRotation(flecs::entity_t e, float qXYZW[4]) const {
        auto it = m_charState.find(e);
        if (it == m_charState.end()) return false;
        std::memcpy(qXYZW, it->second.rotation, 4 * sizeof(float));
        return true;
    }

protected:
    const EnginePhysicsProviderV1* m_t;
    const char* m_version;
    void* m_w = nullptr;           // this Play's world
    void* m_keepAlive = nullptr;   // the provider's process-wide setup, attach to detach

    EnginePhysicsDesc desc(uint32_t bodies, uint32_t movable) const {
        EnginePhysicsDesc d{};
        d.structSize = sizeof d;
        d.gravity[1] = -9.81f;
        d.bodiesHint = bodies;
        d.movableHint = movable;
        return d;
    }

private:
    EnginePhysicsHostServices m_host = physics::hostServices();   // outlives every instance
    dbg::DebugDraw* m_debugDraw = nullptr;                      // ProviderContext
    std::function<bool(uint32_t, float*, float*)> m_meshBounds;  // ProviderContext: RigidBody::fitToMesh
    bool m_drawBodies = false;
    bool m_simRunning = false;
    bool m_hasContent = false;     // a body or character was ever created this Play
    float m_accumulator = 0.0f;
    uint64_t m_tick = 0;           // simulation steps this Play: ContactStream::tick

    // This step's contacts as the provider gave them, with the substep that
    // made each, until the flush turns them into the stream.
    struct StepContact { EnginePhysicsContact c; uint32_t step; };
    std::vector<StepContact> m_stepContacts;
    struct Record { EngContact r; uint32_t step; };
    std::vector<Record> m_records;              // scratch for the sort
    // The entities whose CollisionEvents the last flush gave counts: the next
    // flush zeroes those, and no other body is visited (WO-052).
    std::vector<flecs::entity_t> m_wroteLast;
    std::vector<flecs::entity_t> m_newcomers;   // scratch

    flecs::query<Transform, const RigidBody> m_bodyBackQ;
    flecs::query<Transform, const CharacterController, CharacterState*> m_charBackQ;
    changes::StreamId m_rbStream = 0, m_ccStream = 0, m_tfStream = 0;
    ecs_world_t* m_streamWorld = nullptr;   // where they were subscribed
    uint64_t m_streamEpoch = 0;
    // Entities with a RigidBody or CharacterController not spawned yet: no
    // Transform, refused (parented), or a failed create. Tried each step, as
    // the scan did; empty in a scene that spawns cleanly.
    std::set<flecs::entity_t> m_retry;
    std::vector<changes::Change> m_changes;   // scratch for the stream reads
    std::vector<flecs::entity_t> m_gone;      // scratch
    // ── std::map, NOT unordered_map: ITERATION order is observed ─────────
    // syncRuntimeBodies destroys bodies in m_bodies' order, and a deterministic
    // provider depends on the order of its add and remove calls (Jolt recycles
    // BodyIDs into its contact sort). std::map's order is a function of the
    // live key set alone; an unordered_map's of insertion history. Prior art
    // plus robustness, not a measurement: the gate stays green either way.
    std::map<flecs::entity_t, EnginePhysicsBodyId> m_bodies;
    std::map<flecs::entity_t, EnginePhysicsCharacterId> m_chars;
    // Lookup only, never iterated: hashed.
    std::unordered_map<flecs::entity_t, EnginePhysicsCharacterState> m_charState;   // as of the last step
    // What each body and character was made from. A change to the component
    // that leaves it equal to this (the plugin's own fit to the mesh, a set to
    // the same values) is not a change to the body (BUG-0270).
    std::unordered_map<flecs::entity_t, RigidBody> m_bodyFrom;
    std::unordered_map<flecs::entity_t, CharacterController> m_charFrom;
    std::set<flecs::entity_t> m_remake, m_remakeChars;   // scratch: in id order, for a deterministic provider
    // Warn-once per entity for a refused spawn: syncRuntimeBodies retries every
    // step while the entity exists.
    std::unordered_set<flecs::entity_t> m_warnedSpawn;
    std::vector<EnginePhysicsBodyState> m_rows;   // scratch for the write-back
    std::unordered_map<flecs::entity_t, uint32_t> m_rowOf;   // entity -> row in m_rows, checked on use
    uint64_t m_bodySetVersion = 0;                 // bumped on every spawn and despawn
    uint64_t m_rowOfVersion = ~0ull;
    uint32_t m_rowOfCount = 0;

    void releaseKeepAlive() {
        if (m_keepAlive) m_t->destroy(m_keepAlive);
        m_keepAlive = nullptr;
    }
    void endWorld() {
        if (m_w) m_t->destroy(m_w);   // drains its jobs first, while they can still run
        m_w = nullptr;
        m_bodies.clear();
        ++m_bodySetVersion;
        m_chars.clear();
        m_charState.clear();
        m_bodyFrom.clear();
        m_charFrom.clear();
        m_warnedSpawn.clear();
        m_hasContent = false;
        m_accumulator = 0.0f;
    }

    bool bodyRow(flecs::entity_t e, uint32_t op, EnginePhysicsBodyWrite& w) const {
        auto it = m_bodies.find(e);
        if (!m_w || it == m_bodies.end()) return false;
        w.body = it->second;
        w.op = op;
        return true;
    }
    bool charRow(flecs::entity_t e, uint32_t op, EnginePhysicsCharacterWrite& w) const {
        auto it = m_chars.find(e);
        if (!m_w || it == m_chars.end()) return false;
        w.character = it->second;
        w.op = op;
        return true;
    }

    // ── Two spawns that are REFUSED, loudly, rather than half-working ──────
    // A PHYSICS BODY INSIDE A HIERARCHY. The body lives at world root, so the
    // moment the parent moves, the child's world pose would be decided by the
    // parent and by the simulation at once, silently and continuously, with
    // nothing able to see the disagreement. So it is a refusal, not a rule: the
    // entity stays gameplay-owned and moves with its parent. Attachment belongs
    // to a constraint, which is future work. A choice, not prior art: engines
    // disagree (Godot allows a rigid body under a parent).
    bool refuseSpawn(flecs::entity e, const char* what) {
        flecs::entity par = e.target(flecs::ChildOf);
        if (par && par.is_alive() && par.has<Transform>()) {
            if (m_warnedSpawn.insert(e.id()).second)
                LOG_WARN("Physics", "%s NOT created for entity %llu: it is a child of %llu. A simulated body must "
                         "live at world root — while parented, its pose would be decided by the parent and by "
                         "physics at the same time, with no way to detect the disagreement. Unparent it, or "
                         "leave it gameplay-owned.",
                         what, (unsigned long long)e.id(), (unsigned long long)par.id());
            return true;
        }
        return false;
    }

    void spawnBody(flecs::entity e, const Transform& t, const RigidBody& rb) {
        if (!m_w || refuseSpawn(e, "RigidBody")) return;
        // BOTH COMPONENTS: the character controller wins, the more specific
        // statement of intent; two write-backs over one Transform would fight
        // in query order.
        if (e.has<CharacterController>()) {
            if (m_warnedSpawn.insert(e.id()).second)
                LOG_WARN("Physics", "entity %llu has BOTH a RigidBody and a CharacterController; the body is "
                         "refused and the controller owns it. Two write-backs over one Transform would fight "
                         "in query order.", (unsigned long long)e.id());
            return;
        }
        const RigidBody& fitted = fitBody(e, rb);
        spawnSized(e, t, fitted);
    }

    // A body that fits its mesh is sized from the mesh's bounds, and the sizes
    // found are written back to its RigidBody: a host that cannot see the mesh
    // (a server without the asset) then makes the same body from the saved
    // sizes. No mesh, or no bounds: the sizes as they are.
    const RigidBody& fitBody(flecs::entity e, const RigidBody& rb) {
        if (!rb.fitToMesh || !m_meshBounds) return rb;
        const MeshRenderer* mr = e.try_get<MeshRenderer>();
        float lo[3], hi[3];
        if (!mr || !mr->mesh.valid() || !m_meshBounds(mr->mesh.id, lo, hi)) return rb;
        RigidBody fit = rb;
        if (!fitRigidBodyToBounds(fit, {lo[0], lo[1], lo[2]}, {hi[0], hi[1], hi[2]})) return rb;
        RigidBody* own = e.try_get_mut<RigidBody>();
        if (!own) return rb;
        if (std::memcmp(own, &fit, sizeof fit) != 0) {
            *own = fit;
            const changes::Marks<RigidBody> marks(e.world());
            if (marks.on()) marks.entity(e.id());
        }
        return *own;
    }

    void spawnSized(flecs::entity e, const Transform& t, const RigidBody& rb) {
        // The entity's scale applies to the shape, so physics matches what is
        // drawn (a plane scaled (10,1,10) is not a 1x1x1 box).
        const float sx = std::max(t.scale.x, 0.001f), sy = std::max(t.scale.y, 0.001f), sz = std::max(t.scale.z, 0.001f);
        const float maxS = std::max({sx, sy, sz});
        EnginePhysicsBodyDesc d{};
        d.structSize = sizeof d;
        switch (rb.shape) {
        case PhysicsShape::Sphere:
            d.shape = ENGINE_PHYSICS_SHAPE_SPHERE;
            d.radius = rb.radius * maxS;
            break;
        case PhysicsShape::Capsule:
            d.shape = ENGINE_PHYSICS_SHAPE_CAPSULE;
            d.halfHeight = rb.halfHeight * sy;
            d.radius = rb.radius * std::max(sx, sz);
            break;
        default:
            d.shape = ENGINE_PHYSICS_SHAPE_BOX;
            d.halfExtent[0] = rb.halfExtent.x * sx;
            d.halfExtent[1] = rb.halfExtent.y * sy;
            d.halfExtent[2] = rb.halfExtent.z * sz;
            break;
        }
        d.motion = rb.bodyType == PhysicsBodyType::Static      ? ENGINE_PHYSICS_MOTION_STATIC
                 : rb.bodyType == PhysicsBodyType::Kinematic   ? ENGINE_PHYSICS_MOTION_KINEMATIC
                                                               : ENGINE_PHYSICS_MOTION_DYNAMIC;
        d.mass = rb.mass;
        d.restitution = rb.restitution;
        d.friction = rb.friction;
        d.gravityFactor = rb.useGravity ? 1.0f : 0.0f;
        if (rb.sensor) d.flags |= ENGINE_PHYSICS_BODY_F_SENSOR;
        // The WORLD pose: Transform is local to the parent, if any.
        float wm[16];
        getWorldMatrix(e, wm);
        const bx::Quaternion wr = quatFromMatrix(wm);
        d.position[0] = wm[12]; d.position[1] = wm[13]; d.position[2] = wm[14];
        d.rotation[0] = wr.x; d.rotation[1] = wr.y; d.rotation[2] = wr.z; d.rotation[3] = wr.w;
        d.userId = e.id();
        d.center[0] = rb.center.x * sx; d.center[1] = rb.center.y * sy; d.center[2] = rb.center.z * sz;
        EnginePhysicsBodyId id = 0;
        if (m_t->createBody(m_w, &d, &id) == ENGINE_PHYSICS_OK && id) {
            m_bodies[e.id()] = id;
            m_bodyFrom[e.id()] = rb;
            ++m_bodySetVersion;
            m_hasContent = true;
        } else {
            LOG_WARN("Physics", "Body creation failed for entity %llu", (unsigned long long)e.id());
        }
    }

    void spawnCharacter(flecs::entity e, const Transform&, const CharacterController& cc) {
        if (!m_w || refuseSpawn(e, "CharacterController")) return;
        if (!m_t->createCharacter) {
            if (m_warnedSpawn.insert(e.id()).second)
                LOG_WARN("Physics", "entity %llu has a CharacterController and the %s provider has no characters: "
                         "it is left gameplay-owned", (unsigned long long)e.id(), m_t->name);
            return;
        }
        float wm[16];
        getWorldMatrix(e, wm);
        EnginePhysicsCharacterDesc d{};
        d.structSize = sizeof d;
        d.radius = cc.radius;
        d.height = cc.height;
        d.maxSlopeDeg = cc.maxSlopeDeg;
        d.stepHeight = cc.stepHeight;
        d.mass = cc.mass;
        d.gravityScale = cc.gravityScale;
        // The entity's transform is the RENDER origin; the character's is the
        // FEET, footOffset below it.
        d.position[0] = wm[12]; d.position[1] = wm[13] - cc.footOffset; d.position[2] = wm[14];
        d.userId = e.id();
        EnginePhysicsCharacterId id = 0;
        if (m_t->createCharacter(m_w, &d, &id) == ENGINE_PHYSICS_OK && id) {
            m_chars[e.id()] = id;
            m_charFrom[e.id()] = cc;
            m_hasContent = true;
        }
    }

    // Bodies are born at Play, but gameplay CLONES entities mid-play
    // (spawners) and destroys them (deaths). Without this, runtime spawns are
    // ghosts (raycasts pass through) and despawned entities leave invisible
    // colliders behind.
    // What changed since the last step, instead of a scan of every body and
    // character each step: spawns and despawns from the components' streams,
    // kinematic targets and character headings from Transform's. Subscribed
    // only once the world has physics content, so an empty game makes no
    // stream (DR-0011, empty_game_budget_test). A new subscriber is queued
    // every entity already there as ADDED: spawned below if not yet.
    void subscribeOnContent(flecs::world& ecs) {
        if (m_rbStream) return;
        if (ecs.count<RigidBody>() == 0 && ecs.count<CharacterController>() == 0) return;
        changes::Streams& streams = changes::Streams::ensure(ecs.c_ptr());
        m_rbStream = streams.subscribe(ecs.id<RigidBody>());
        m_ccStream = streams.subscribe(ecs.id<CharacterController>());
        m_tfStream = streams.subscribe(ecs.id<Transform>());
        m_streamWorld = ecs.c_ptr();
        m_streamEpoch = streams.epoch();
    }

    void syncRuntimeBodies(flecs::world& ecs) {
        subscribeOnContent(ecs);
        changes::Streams* st = m_rbStream ? changes::Streams::of(ecs.c_ptr()) : nullptr;
        if (!st) return;
        // In entity-id order, spawns before despawns, as the scan over
        // std::maps did: a deterministic provider depends on the order of
        // its add and remove calls.
        auto drain = [&](changes::StreamId id) {
            m_changes.clear();
            constexpr uint32_t kBatch = 256;
            changes::Change buf[kBatch];
            for (uint32_t n; (n = st->read(id, buf, kBatch)) > 0;) {
                m_changes.insert(m_changes.end(), buf, buf + n);
                if (n < kBatch) break;
            }
        };
        drain(m_rbStream);
        m_gone.clear();
        m_remake.clear();
        m_remakeChars.clear();
        // A change to one that has a body: made again from it, if it differs
        // from what the body was made from. The body kept the descriptor it
        // was created with, and a sensor, a size or Dynamic to Kinematic set
        // during Play reached the ECS alone (BUG-0270).
        for (const changes::Change& c : m_changes) {
            if (c.kind == changes::Kind::Removed) m_gone.push_back(c.entity);
            else if (!m_bodies.count(c.entity)) m_retry.insert(c.entity);
            else m_remake.insert(c.entity);
        }
        drain(m_ccStream);
        std::vector<flecs::entity_t> goneChars;
        for (const changes::Change& c : m_changes) {
            if (c.kind == changes::Kind::Removed) goneChars.push_back(c.entity);
            else if (!m_chars.count(c.entity)) m_retry.insert(c.entity);
            else m_remakeChars.insert(c.entity);
        }
        for (auto it = m_retry.begin(); it != m_retry.end();) {
            const flecs::entity e = ecs.entity(*it);
            bool waiting = false;
            if (e.is_alive() && e.has<Transform>()) {
                if (e.has<RigidBody>() && !m_bodies.count(e.id())) {
                    spawnBody(e, e.get<Transform>(), e.get<RigidBody>());
                    waiting |= !m_bodies.count(e.id());
                }
                if (e.has<CharacterController>() && !m_chars.count(e.id())) {
                    spawnCharacter(e, e.get<Transform>(), e.get<CharacterController>());
                    waiting |= !m_chars.count(e.id()) && m_t->createCharacter;
                }
            } else {
                waiting = e.is_alive() && (e.has<RigidBody>() || e.has<CharacterController>());
            }
            it = waiting ? std::next(it) : m_retry.erase(it);
        }
        // A body goes with its entity, and with its RigidBody: an entity that
        // lives on without one (a pickup, a kit's engRemoveComponent) must not
        // leave a collider behind.
        // total: plain ids.
        std::sort(m_gone.begin(), m_gone.end());
        for (flecs::entity_t id : m_gone) {
            auto it = m_bodies.find(id);
            if (it == m_bodies.end()) continue;
            m_t->destroyBody(m_w, it->second);
            m_bodies.erase(it);
            m_bodyFrom.erase(id);
            ++m_bodySetVersion;
        }
        // total: plain ids.
        std::sort(goneChars.begin(), goneChars.end());
        for (flecs::entity_t id : goneChars) {
            auto it = m_chars.find(id);
            if (it == m_chars.end()) continue;
            m_t->destroyCharacter(m_w, it->second);
            m_charState.erase(id);
            m_charFrom.erase(id);
            const flecs::entity e = ecs.entity(id);
            if (e.is_alive()) e.remove<CharacterState>();
            m_chars.erase(it);
        }
        for (flecs::entity_t id : m_remake) remakeBody(ecs.entity(id));
        for (flecs::entity_t id : m_remakeChars) remakeCharacter(ecs.entity(id));
    }

    static bool sameBody(const RigidBody& a, const RigidBody& b) {
        return a.bodyType == b.bodyType && a.shape == b.shape && a.mass == b.mass && a.restitution == b.restitution &&
               a.friction == b.friction && a.useGravity == b.useGravity && a.fitToMesh == b.fitToMesh &&
               a.sensor == b.sensor && a.halfExtent.x == b.halfExtent.x && a.halfExtent.y == b.halfExtent.y &&
               a.halfExtent.z == b.halfExtent.z && a.radius == b.radius && a.halfHeight == b.halfHeight &&
               a.center.x == b.center.x && a.center.y == b.center.y && a.center.z == b.center.z;
    }
    static bool sameCharacter(const CharacterController& a, const CharacterController& b) {
        return a.radius == b.radius && a.height == b.height && a.maxSlopeDeg == b.maxSlopeDeg &&
               a.stepHeight == b.stepHeight && a.mass == b.mass && a.gravityScale == b.gravityScale &&
               a.footOffset == b.footOffset;
    }

    // A body made again from its changed RigidBody, where its Transform is
    // now, moving on at the speed it had (its spin is not kept). The provider
    // has no call to change a body's shape, type or flags in place.
    void remakeBody(flecs::entity e) {
        auto it = m_bodies.find(e.id());
        const RigidBody* rb = e.is_alive() ? e.try_get<RigidBody>() : nullptr;
        if (it == m_bodies.end() || !rb || !e.has<Transform>()) return;
        if (auto from = m_bodyFrom.find(e.id()); from != m_bodyFrom.end() && sameBody(from->second, *rb)) return;
        EnginePhysicsBodyState was{};
        const bool known = m_t->getBodyState(m_w, &it->second, 1, &was, sizeof was) == ENGINE_PHYSICS_OK && was.body;
        m_t->destroyBody(m_w, it->second);
        m_bodies.erase(it);
        m_bodyFrom.erase(e.id());
        ++m_bodySetVersion;
        const RigidBody now = *rb;   // spawnBody's fit may write the component
        spawnBody(e, e.get<Transform>(), now);
        auto made = m_bodies.find(e.id());
        if (made == m_bodies.end()) { m_retry.insert(e.id()); return; }
        const RigidBody& built = m_bodyFrom[e.id()];
        if (known && built.bodyType == PhysicsBodyType::Dynamic) {
            EnginePhysicsBodyWrite w{};
            w.body = made->second;
            w.op = ENGINE_PHYSICS_WRITE_SET_VELOCITY;
            for (int i = 0; i < 3; ++i) w.vector[i] = was.linearVelocity[i];
            m_t->writeBodies(m_w, &w, 1, sizeof w);
        }
    }

    // The same for a character: made again where its Transform is.
    void remakeCharacter(flecs::entity e) {
        auto it = m_chars.find(e.id());
        const CharacterController* cc = e.is_alive() ? e.try_get<CharacterController>() : nullptr;
        if (it == m_chars.end() || !cc || !e.has<Transform>()) return;
        if (auto from = m_charFrom.find(e.id()); from != m_charFrom.end() && sameCharacter(from->second, *cc)) return;
        m_t->destroyCharacter(m_w, it->second);
        m_chars.erase(it);
        m_charState.erase(e.id());
        m_charFrom.erase(e.id());
        spawnCharacter(e, e.get<Transform>(), *cc);
        if (!m_chars.count(e.id())) m_retry.insert(e.id());
    }

    // ── ECS -> physics, for the two things physics does NOT own ─────────────
    // BUG-0058: a KINEMATIC body is driven by the ECS Transform. Gameplay says
    // where the platform should be; the provider carries it there with a real
    // velocity, so bodies riding it are pushed (DR-0001).
    // BUG-0059: a CHARACTER's heading is pushed in, never read back. The
    // provider keeps only the turn about the character's up axis: pitch and
    // roll belong to the camera, and the FPS kit writes both into its player's
    // Transform.
    void pushEcsToPhysics(flecs::world& ecs) {
        // Only what was written since the last step (the Transform stream):
        // the provider keeps a kinematic target and a heading until changed.
        changes::Streams* st = m_tfStream ? changes::Streams::of(ecs.c_ptr()) : nullptr;
        if (!st) return;
        std::vector<EnginePhysicsBodyWrite> rows;
        std::vector<EnginePhysicsCharacterWrite> crows;
        constexpr uint32_t kBatch = 256;
        changes::Change buf[kBatch];
        for (uint32_t n; (n = st->read(m_tfStream, buf, kBatch)) > 0;) {
            for (uint32_t i = 0; i < n; ++i) {
                if (buf[i].kind == changes::Kind::Removed) continue;
                const flecs::entity_t id = buf[i].entity;
                auto b = m_bodies.find(id);
                auto c = b == m_bodies.end() ? m_chars.find(id) : m_chars.end();
                if (b == m_bodies.end() && c == m_chars.end()) continue;
                const flecs::entity e = ecs.entity(id);
                if (b != m_bodies.end()) {
                    const RigidBody* rb = e.try_get<RigidBody>();
                    if (!rb || rb->bodyType != PhysicsBodyType::Kinematic) continue;
                }
                float wm[16];
                getWorldMatrix(e, wm);
                const bx::Quaternion wr = quatFromMatrix(wm);
                if (b != m_bodies.end()) {
                    EnginePhysicsBodyWrite w{};
                    w.body = b->second;
                    w.op = ENGINE_PHYSICS_WRITE_MOVE_KINEMATIC;
                    w.position[0] = wm[12]; w.position[1] = wm[13]; w.position[2] = wm[14];
                    w.rotation[0] = wr.x; w.rotation[1] = wr.y; w.rotation[2] = wr.z; w.rotation[3] = wr.w;
                    rows.push_back(w);
                } else {
                    EnginePhysicsCharacterWrite w{};
                    w.character = c->second;
                    w.op = ENGINE_PHYSICS_CHAR_SET_ROTATION;
                    w.vector[0] = wr.x; w.vector[1] = wr.y; w.vector[2] = wr.z; w.vector[3] = wr.w;
                    crows.push_back(w);
                }
            }
            if (n < kBatch) break;
        }
        if (!rows.empty()) m_t->writeBodies(m_w, rows.data(), (uint32_t)rows.size(), sizeof rows[0]);
        if (!crows.empty()) m_t->writeCharacters(m_w, crows.data(), (uint32_t)crows.size(), sizeof crows[0]);
    }

    // ── Physics -> ECS: dynamic bodies, as a MARKED write (WO-072) ─────────
    // Every dynamic body's pose is written back every step (READ_ALL), as
    // before the seam: physics owns a dynamic body's pose, and a gameplay
    // write to it is discarded even while the body sleeps (BUG-0057;
    // transform_authority_test). Only the ones that MOVED are reported to the
    // change stream, so a resting pile reports nothing and the renderer
    // re-uploads nothing. Kinematic bodies are gameplay-owned and not written
    // back: the round trip through a velocity would drift them by ULPs.
    void writeBackTransforms(flecs::world& ecs) {
        m_rows.resize(std::max<size_t>(m_bodies.size(), 1));
        uint32_t n = 0;
        for (;;) {
            const uint32_t page = (uint32_t)m_rows.size() - n;
            const uint32_t got = m_t->readBodies(m_w, ENGINE_PHYSICS_READ_ALL, m_rows.data() + n, page, sizeof m_rows[0]);
            n += got;
            if (got < page) break;
            m_rows.resize(m_rows.size() * 2);
        }
        if (!n) return;
        // Entity -> row, kept across steps and checked on use: the rows come
        // in the same order while the set of bodies does not change, so a
        // steady scene rebuilds nothing (rebuilding it each step cost 2 000
        // allocations at the 2 000-box pile). A wrong or missing entry
        // rebuilds it, at most once a call; a missing one is trusted only
        // while no body was spawned or destroyed since it was built.
        bool rebuilt = false;
        auto rowOf = [&](flecs::entity_t id) -> const EnginePhysicsBodyState* {
            auto it = m_rowOf.find(id);
            if (it != m_rowOf.end() && it->second < n && m_rows[it->second].userId == id)
                return &m_rows[it->second];
            if (rebuilt || (it == m_rowOf.end() && m_rowOfVersion == m_bodySetVersion && m_rowOfCount == n))
                return nullptr;
            m_rowOf.clear();
            for (uint32_t i = 0; i < n; ++i) m_rowOf[m_rows[i].userId] = i;
            m_rowOfVersion = m_bodySetVersion;
            m_rowOfCount = n;
            rebuilt = true;
            it = m_rowOf.find(id);
            return it != m_rowOf.end() ? &m_rows[it->second] : nullptr;
        };
        const changes::Marks<Transform> marks(ecs);
        m_bodyBackQ.each([&](flecs::entity e, Transform& t, const RigidBody& rb) {
                if (rb.bodyType != PhysicsBodyType::Dynamic) return;
                const EnginePhysicsBodyState* row = rowOf(e.id());
                if (!row) return;
                const EnginePhysicsBodyState& s = *row;
                const Transform was = t;
                // The provider's pose is WORLD space and Transform is LOCAL:
                // under a parent, convert, or the parent is applied twice.
                flecs::entity par = e.target(flecs::ChildOf);
                if (par && par.is_alive() && par.has<Transform>()) {
                    float world[16];
                    rotationMatrix(bx::Quaternion{s.rotation[0], s.rotation[1], s.rotation[2], s.rotation[3]}, world);
                    world[12] = s.position[0]; world[13] = s.position[1]; world[14] = s.position[2];
                    float parentWorld[16];
                    getWorldMatrix(par, parentWorld);
                    bx::Vec3 lp{0, 0, 0};
                    bx::Quaternion lr{0, 0, 0, 1};
                    // nullptr scale: the authored local scale is kept.
                    worldToLocalPose(lp, lr, nullptr, world, parentWorld);
                    t.position = lp;
                    t.rotation = lr;
                } else {
                    t.position = {s.position[0], s.position[1], s.position[2]};
                    t.rotation = {s.rotation[0], s.rotation[1], s.rotation[2], s.rotation[3]};
                }
                if (marks.on() && (std::memcmp(&was.position, &t.position, sizeof t.position) != 0 ||
                                   std::memcmp(&was.rotation, &t.rotation, sizeof t.rotation) != 0))
                    marks.entity(e.id());
            });
    }

    // Characters, also MARKED: one is reported only when its position moved.
    // CharacterState is not reported: nothing that keeps a copy of the world
    // reads it. It is added at a character's first step, then only written.
    void writeBackCharacters(flecs::world& ecs) {
        if (m_chars.empty()) return;
        EnginePhysicsCharacterState rows[64];
        for (uint32_t n; (n = m_t->readCharacters(m_w, rows, 64, sizeof rows[0])) > 0;) {
            for (uint32_t i = 0; i < n; ++i) m_charState[rows[i].userId] = rows[i];
            if (n < 64) break;
        }
        std::vector<flecs::entity_t> fresh;
        const changes::Marks<Transform> marks(ecs);
        m_charBackQ.each([&](flecs::entity e, Transform& t, const CharacterController& cc, CharacterState* cs) {
                auto it = m_charState.find(e.id());
                if (it == m_charState.end() || !m_chars.count(e.id())) return;
                const bx::Vec3 was = t.position;
                // Lift the render origin back above the feet by footOffset.
                const float rx = it->second.position[0];
                const float ry = it->second.position[1] + cc.footOffset;
                const float rz = it->second.position[2];
                flecs::entity par = e.target(flecs::ChildOf);
                if (par && par.is_alive() && par.has<Transform>()) {
                    float world[16];
                    bx::mtxIdentity(world);
                    world[12] = rx; world[13] = ry; world[14] = rz;
                    float parentWorld[16];
                    getWorldMatrix(par, parentWorld);
                    float local[16];
                    // Clamps a singular parent instead of inverting to
                    // identity (core/transform_utils.h).
                    worldToLocalMatrix(local, world, parentWorld);
                    t.position = {local[12], local[13], local[14]};
                } else {
                    t.position = {rx, ry, rz};
                }
                if (cs) cs->grounded = (it->second.flags & ENGINE_PHYSICS_CHAR_F_GROUNDED) != 0;
                else fresh.push_back(e.id());
                if (marks.on() && std::memcmp(&was, &t.position, sizeof was) != 0) marks.entity(e.id());
            });
        for (flecs::entity_t id : fresh)   // not while the query holds their table
            ecs.entity(id).set<CharacterState>({(m_charState[id].flags & ENGINE_PHYSICS_CHAR_F_GROUNDED) != 0});
    }

    // ── The contact stream and CollisionEvents (WO-052) ───────────────────
    void readStepContacts(uint32_t step) {
        EnginePhysicsContact buf[256];
        for (;;) {
            std::memset(buf, 0, sizeof buf);   // a provider before WO-052 leaves the tail alone
            const uint32_t n = m_t->readContacts(m_w, buf, 256, sizeof buf[0]);
            for (uint32_t i = 0; i < n; ++i) m_stepContacts.push_back({buf[i], step});
            if (n < 256) break;
        }
    }

    // Every contact twice, once from each side, sorted by (self, step, other,
    // end before begin), then by the payload so the order is total. That is
    // the stream; a body's CollisionEvents names its run of it. A body keeps
    // its CollisionEvents from its first contact on: adding and removing it
    // moved bodies between archetype tables every tick (Sim.post 9 us at 1 000
    // bodies, 443 us at 2 000, WO-048). And only the bodies the last flush
    // wrote are zeroed, so a quiet step costs what the last step's contacts
    // cost, not a walk over every body that ever touched (WO-052).
    //
    // The order used to be by pair with ends first, across the whole frame:
    // a pair that began in one substep and ended in a later one would have
    // read as ended, then began. One substep per simulation step today, so it
    // never showed; the step index keeps it right if that changes.
    void flushCollisionEvents(flecs::world& ecs) {
        ContactStream* stream = ecs.try_get_mut<ContactStream>();
        if (!stream) return;
        for (flecs::entity_t id : m_wroteLast) {
            flecs::entity e = ecs.entity(id);
            if (!e.is_alive()) continue;
            if (CollisionEvents* ce = e.try_get_mut<CollisionEvents>()) ce->entered = ce->exited = 0;
        }
        m_wroteLast.clear();
        stream->tick = m_tick;
        stream->records.clear();
        if (m_stepContacts.empty()) return;

        m_records.clear();
        m_records.reserve(m_stepContacts.size() * 2);
        for (const StepContact& sc : m_stepContacts) {
            const EnginePhysicsContact& c = sc.c;
            const EngContactKind kind = c.began ? ENG_CONTACT_BEGAN : ENG_CONTACT_ENDED;
            EngContact a{};
            a.self = c.userA; a.other = c.userB; a.kind = kind;
            a.point = {c.point[0], c.point[1], c.point[2]};
            a.normal = {c.normal[0], c.normal[1], c.normal[2]};
            a.speed = c.speed;
            EngContact b = a;
            b.self = c.userB; b.other = c.userA;
            b.normal = {-c.normal[0], -c.normal[1], -c.normal[2]};
            if (b.normal.x == 0.0f) b.normal.x = 0.0f;   // no -0: the hash and the order see bits
            if (b.normal.y == 0.0f) b.normal.y = 0.0f;
            if (b.normal.z == 0.0f) b.normal.z = 0.0f;
            m_records.push_back({a, sc.step});
            m_records.push_back({b, sc.step});
        }
        m_stepContacts.clear();
        // total: two it leaves equal are the same record.
        std::sort(m_records.begin(), m_records.end(), [](const Record& x, const Record& y) {
            if (x.r.self != y.r.self) return x.r.self < y.r.self;
            if (x.step != y.step) return x.step < y.step;
            if (x.r.other != y.r.other) return x.r.other < y.r.other;
            if (x.r.kind != y.r.kind) return x.r.kind < y.r.kind;   // ENDED (0) first
            return std::memcmp(&x.r.point, &y.r.point, sizeof(EngVec3) * 2 + sizeof(float)) < 0;
        });
        // A record whose self is gone has no reader; one whose other is gone
        // is kept (the header says to check).
        for (const Record& rec : m_records)
            if (ecs.is_alive(rec.r.self)) stream->records.push_back(rec.r);

        // A body's FIRST contact gives it the component: the one structural
        // change, once per body, in entity-id order (the stream's), deferred
        // and flushed before the fill so every pointer below is taken after
        // the last move.
        m_newcomers.clear();
        for (const EngContact& r : stream->records)
            if ((m_newcomers.empty() || m_newcomers.back() != r.self) && !ecs.entity(r.self).has<CollisionEvents>())
                m_newcomers.push_back(r.self);
        if (!m_newcomers.empty()) {
            ecs.defer_begin();
            for (flecs::entity_t id : m_newcomers) ecs.entity(id).add<CollisionEvents>();
            ecs.defer_end();
        }
        const std::vector<EngContact>& recs = stream->records;
        for (uint32_t i = 0; i < (uint32_t)recs.size();) {
            uint32_t j = i, in = 0, out = 0;
            for (; j < recs.size() && recs[j].self == recs[i].self; ++j)
                (recs[j].kind == ENG_CONTACT_BEGAN ? in : out) += 1;
            if (CollisionEvents* ce = ecs.entity(recs[i].self).try_get_mut<CollisionEvents>()) {
                ce->tick = m_tick;
                ce->first = i;
                ce->entered = in;
                ce->exited = out;
                m_wroteLast.push_back(recs[i].self);
            }
            i = j;
        }
    }
};
