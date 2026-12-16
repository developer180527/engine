// ── sim_classification — which components ARE the simulation ────────────────
//
// The answer to "what is simulation state in this engine", as data rather than
// as something you reconstruct by reading systems. Called from the same place
// MetaRegistry::registerAll is, and deliberately NOT part of it: reflection
// (what the inspector and the scene serializer can see) and reproducibility
// (what a divergence would be observable in) are different questions with
// different answers, and merging them makes both wrong.
//
// ── THE GOVERNING RULE ──────────────────────────────────────────────────────
//   ** Hash every field that can influence FUTURE simulation behaviour. **
//
// Not "every field", and not "the fields that happen to be serialized".
// Animator::fade is a crossfade DURATION — it changes the sampled pose over
// subsequent ticks, so it is in, even though a first pass at this list left it
// out. Camera::fov changes what you see and nothing the simulation does, so
// Camera is out entirely.
//
// Each exemption carries a written reason. An exemption without one is
// indistinguishable from an oversight, and the registry refuses it.
#include "runtime/sim_classification.h"

#include <algorithm>
#include <vector>

#include <bx/math.h>

#include "components/animator.h"
#include "components/camera.h"
#include "components/camera_look.h"
#include "components/colour_grading.h"
#include "components/character_controller.h"
#include "components/character_state.h"
#include "components/collision_events.h"
#include "components/entity_id.h"
#include "components/entity_id_util.h"   // StableIdSequence, StableIdIndex
#include "components/event_component.h"  // EventRegistry
#include "components/sim_random.h"
#include "components/timers.h"
#include "runtime/scripting/script_services.h"   // PhysicsServiceRef, AudioServiceRef
#include "runtime/sim_hash.h"
#include "scene/unknown_components.h"
#include "components/light.h"
#include "components/lod_mesh.h"
#include "components/mesh_renderer.h"
#include "components/name.h"
#include "components/prev_transform.h"
#include "components/rigid_body.h"
#include "components/script_component.h"
#include "components/skinned_mesh.h"
#include "components/spinner.h"
#include "scene/unresolved_mesh.h"
#include "components/mesh_placeholder.h"
#include "components/nav_mesh.h"
#include "components/prefab_link.h"
#include "core/transform.h"
#include "components/contact_stream.h"
#include "scene/reflected_serde.h"          // reflected::ReflectedPending

namespace simhash {
namespace {

void hashVec3(const bx::Vec3& v, Digest& d) { d.f32(v.x); d.f32(v.y); d.f32(v.z); }
void hashQuat(const bx::Quaternion& q, Digest& d) {
    d.f32(q.x); d.f32(q.y); d.f32(q.z); d.f32(q.w);
}

void hTransform(flecs::entity, const void* p, Digest& d) {
    const auto& t = *static_cast<const Transform*>(p);
    hashVec3(t.position, d); hashQuat(t.rotation, d); hashVec3(t.scale, d);
}

void hRigidBody(flecs::entity, const void* p, Digest& d) {
    const auto& r = *static_cast<const RigidBody*>(p);
    d.i32(static_cast<int32_t>(r.bodyType));
    d.i32(static_cast<int32_t>(r.shape));
    d.f32(r.mass); d.f32(r.restitution); d.f32(r.friction);
    d.boolean(r.useGravity);
    hashVec3(r.halfExtent, d);
    d.f32(r.radius); d.f32(r.halfHeight);
    d.boolean(r.fitToMesh);
    hashVec3(r.center, d);
    d.boolean(r.sensor);
}

// The mesh paths are found on: two runs on different meshes walk apart.
void hNavMesh(flecs::entity, const void* p, Digest& d) {
    const auto& n = *static_cast<const NavMesh*>(p);
    d.f32(n.agentRadius); d.f32(n.agentHeight); d.f32(n.agentMaxClimb); d.f32(n.agentMaxSlope); d.f32(n.cellSize);
    d.str(n.mesh);
    d.u64(n.sourceHash);
    d.u32((uint32_t)n.polygons);
}

void hCharacterController(flecs::entity, const void* p, Digest& d) {
    const auto& c = *static_cast<const CharacterController*>(p);
    d.f32(c.radius); d.f32(c.height); d.f32(c.maxSlopeDeg); d.f32(c.stepHeight);
    d.f32(c.mass); d.f32(c.gravityScale); d.f32(c.footOffset);
}

void hCharacterState(flecs::entity, const void* p, Digest& d) {
    d.boolean(static_cast<const CharacterState*>(p)->grounded);   // per-step state a script can read
}

// A body's counts into this step's contact stream (WO-052).
void hCollisionEvents(flecs::entity, const void* p, Digest& d) {
    const auto& c = *static_cast<const CollisionEvents*>(p);
    d.u64(c.tick); d.u32(c.first); d.u32(c.entered); d.u32(c.exited);
}

// STORED ORDER, deliberately unsorted. It is the order scripts and kits
// iterate, so sorting here would make the gate blind to exactly the
// nondeterminism it exists to catch (contacts arrive from Jolt's workers in a
// thread race, BUG-0054). The order is made at the source,
// PhysicsPlugin::flushCollisionEvents.
void hContactStream(flecs::entity, const void* p, Digest& d) {
    const auto& s = *static_cast<const ContactStream*>(p);
    d.u64(s.tick);
    d.u64(s.records.size());
    for (const EngContact& r : s.records) {
        d.u64(r.self); d.u64(r.other); d.u32(r.kind);
        d.f32(r.point.x); d.f32(r.point.y); d.f32(r.point.z);
        d.f32(r.normal.x); d.f32(r.normal.y); d.f32(r.normal.z);
        d.f32(r.speed);
    }
}

// `clip` is excluded as a session-local handle whose id carries no meaning
// across runs; WHICH clip is playing is fully determined by clipPath+clipIndex,
// which are hashed. `fade` IS included — it is the crossfade duration and
// changes the pose sampled on subsequent ticks.
void hAnimator(flecs::entity, const void* p, Digest& d) {
    const auto& a = *static_cast<const Animator*>(p);
    d.str(a.clipPath);
    d.i32(a.clipIndex);
    d.f32(a.time); d.f32(a.speed); d.f32(a.fade);
    d.boolean(a.playing); d.boolean(a.looping);
}

// Name IS simulation state, and this was challenged in review. engFindEntity
// is exposed to every script as eng.findEntity (src/capi/eng_world.cpp),
// so renaming an entity changes which entity a script resolves. Verified, not
// assumed.
void hName(flecs::entity, const void* p, Digest& d) {
    d.str(static_cast<const Name*>(p)->value);
}

// instanceId is backend-owned (a Lua registry index) and carries no meaning
// across runs. scriptPath selects the behaviour; started gates onStart.
void hScriptComponent(flecs::entity, const void* p, Digest& d) {
    const auto& s = *static_cast<const ScriptComponent*>(p);
    d.str(s.scriptPath);
    d.boolean(s.started);
}

void hEntityId(flecs::entity, const void* p, Digest& d) {
    d.u64(static_cast<const EntityId*>(p)->value);
}

// The next id a simulation mints (WO-097): two runs that disagree on it will
// mint different ids from here on.
void hStableIdSequence(flecs::entity, const void* p, Digest& d) {
    d.u64(static_cast<const StableIdSequence*>(p)->next);
}

// A stream not drawn from yet is as the seed makes it, and two sessions that
// draw nothing are the same whatever their seeds: the seed itself is not hashed.
void hSimRandom(flecs::entity, const void* p, Digest& d) {
    const auto& r = *static_cast<const SimRandom*>(p);
    d.u64(r.streams.size());
    for (const auto& [name, state] : r.streams) { d.str(name); d.u64(state); }
}

// What each will do, in the order they were made. Not the ids (the seed's, see
// hSimRandom) nor the owner, a pointer.
void hTimers(flecs::entity, const void* p, Digest& d) {
    const auto& t = *static_cast<const Timers*>(p);
    std::vector<uint32_t> ids;
    ids.reserve(t.live.size());
    // order-free: sorted below.
    for (const auto& [id, timer] : t.live) ids.push_back(id);
    // total: ids, each once.
    std::sort(ids.begin(), ids.end());
    d.u64(ids.size());
    for (const uint32_t id : ids) {
        const Timers::Timer& timer = t.live.at(id);
        d.f64(timer.start); d.f64(timer.period); d.boolean(timer.repeat); d.u64(timer.taken);
    }
}

void hSpinner(flecs::entity, const void* p, Digest& d) {
    const auto& s = *static_cast<const Spinner*>(p);
    d.f32(s.speedYaw); d.f32(s.speedPitch);
}

}  // namespace

void registerClassification(flecs::world& w) {
    if (w.template component<Transform>().template has<SimState>()) return;  // idempotent

    // ── Simulation state ────────────────────────────────────────────────────
    declare<Transform>(w,           hTransform);
    declare<RigidBody>(w,           hRigidBody);
    declare<CharacterController>(w, hCharacterController);
    declare<CharacterState>(w,      hCharacterState);
    declare<CollisionEvents>(w,     hCollisionEvents);
    declare<ContactStream>(w,       hContactStream);
    declare<Animator>(w,            hAnimator);
    declare<Name>(w,                hName);
    declare<ScriptComponent>(w,     hScriptComponent);
    declare<EntityId>(w,            hEntityId);
    declare<Spinner>(w,             hSpinner);
    declare<StableIdSequence>(w,    hStableIdSequence);
    declare<NavMesh>(w,             hNavMesh);
    declare<SimRandom>(w,           hSimRandom);
    declare<Timers>(w,              hTimers);

    // ── Not simulation state, each with its reason ──────────────────────────
    exempt<StableIdIndex>(w,
        "an index of who holds which stable id — derived from EntityId, which is hashed");
    exempt<EventRegistry>(w,
        "which component types are events — made by code at start; an event's age is hashed "
        "with the entity that holds it");
    exempt<PhysicsServiceRef>(w, "a pointer to the provider; what physics does reaches hashed components");
    exempt<AudioServiceRef>(w,   "a pointer to the provider; sound is presentation");
    exempt<UnknownComponents>(w,
        "load-time bookkeeping — components of a kit that is not loaded, kept for the save; never simulated");
    exempt<bx::Vec3>(w,       "a type fields are made of, registered for reflection; hashed inside what holds it");
    exempt<bx::Quaternion>(w, "a type fields are made of, registered for reflection; hashed inside what holds it");
    exempt<PrevTransform>(w,
        "render interpolation snapshot — derived from Transform every tick, "
        "never read by the simulation");
    exempt<SkinnedMesh>(w,
        "paletteSlot is an allocation from a mutex-guarded global pool acquired "
        "on job workers (animation/skin_palette.h), so it is nondeterministic "
        "BY CONSTRUCTION and is a render resource, not simulation state");
    exempt<Camera>(w,       "presentation — projection and framing, read by the renderer");
    // Written at RENDER RATE by a look controller and composed by
    // PrimaryCameraFinder. Exempt because it is presentation: it decides what
    // is drawn and nothing in the simulation reads it. This exemption is the
    // whole point of the component — before it, the same aim was written into
    // Transform.rotation, which IS hashed, making a render-rate write reach
    // simulation state (BUG-0053's class). See components/camera_look.h for
    // what this does NOT fix.
    exempt<CameraLook>(w,   "presentation — where the camera is aimed, latched "
                            "at render rate so look does not lag the frame");
    exempt<ColourGrading>(w, "presentation — exposure, tone map and grade: how "
                             "the picture looks, read only by the renderer");
    exempt<Light>(w,        "presentation — shading parameters");
    exempt<LodMesh>(w,      "presentation — which detail level to draw");
    exempt<MeshRenderer>(w, "presentation — which mesh and material to draw");
    exempt<UnresolvedMesh>(w,
        "load-time bookkeeping — an authored mesh reference the loader could not "
        "resolve, kept so a save writes it back (WO-029); never simulated");
    exempt<UnresolvedMaterial>(w,
        "load-time bookkeeping — an authored material name that did not resolve, "
        "kept so a save writes it back (BUG-0267); never simulated");
    exempt<MeshPlaceholder>(w,
        "load-time bookkeeping — which MeshRenderer handle is the stand-in shown "
        "while the real mesh cooks or failed to (WO-018); never simulated");
    exempt<reflected::ReflectedPending>(w,
        "load-time bookkeeping — blobs awaiting a component type that has not "
        "registered yet; consumed by reflected::applyPending, never simulated");
    exempt<PrefabInstance>(w,
        "authoring bookkeeping — which prefab file an instance was placed from, "
        "read by the editor and the scene save (WO-126); never simulated");
    exempt<PrefabPart>(w,
        "authoring bookkeeping — which instance and which prefab entity an entity "
        "copies, read by the editor and the scene save (WO-126); never simulated");
}

}  // namespace simhash
