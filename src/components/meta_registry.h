#pragma once
#include "components/serde_transient.h"
#include <flecs.h>
#include <bx/math.h>
#include "core/transform.h"
#include "components/name.h"
#include "components/mesh_renderer.h"
#include "components/camera.h"
#include "components/camera_look.h"
#include "components/colour_grading.h"
#include "components/spinner.h"
#include "components/rigid_body.h"
#include "components/character_state.h"
#include "components/collision_events.h"
#include "components/script_component.h"
#include "components/entity_id.h"
#include "components/entity_id_util.h"   // watchStableIds
#include "components/event_component.h"
#include "core/logger.h"

// ── MetaRegistry ───────────────────────────────────────────────────────────
// Registers all engine component types with the flecs meta addon.
// One registration site drives everything downstream:
//   - flecs world inspector / REST API
//   - future Lua FFI typedef generation
//   - future Blueprint node pin types
//   - future editor inspector auto-generation
//
// Call registerAll() once after flecs::world is created, before any
// entities are spawned. Safe to call on both editor and game worlds.
namespace MetaRegistry {

inline void registerAll(flecs::world& ecs) {
    ecs.component<SerdeTransient>();   // serde-skip marker (see its header)
    // Event machinery: the type tag + the staleness relation, and the sweeper's
    // registry singleton so kits can events::declare<T>() the moment they load
    // (their onSimulationStart runs after this on every sim world).
    ecs.component<EventComponent>();
    ecs.component<EventStale>();
    ecs.ensure<EventRegistry>();
    // ── Primitive math types ───────────────────────────────────────────────
    // Register bx vector/quaternion types so component members that use
    // them are fully described in the meta schema.
    ecs.component<bx::Vec3>()
        .member<float>("x")
        .member<float>("y")
        .member<float>("z");

    ecs.component<bx::Quaternion>()
        .member<float>("x")
        .member<float>("y")
        .member<float>("z")
        .member<float>("w");

    // ── Core components ────────────────────────────────────────────────────
    ecs.component<Transform>()
        .member<bx::Vec3>("position")
        .member<bx::Quaternion>("rotation")
        .member<bx::Vec3>("scale");

    // Name: std::string is not trivially meta-serializable.
    // Registered by name only — field-level access goes through the
    // inspector panel directly until we add an opaque string descriptor.
    ecs.component<Name>();

    // MeshRenderer: handle IDs are opaque uint32 — register by name.
    // Field-level meta added when we build the Blueprint node system.
    ecs.component<MeshRenderer>();

    // Camera: register inspectable fields
    ecs.component<Camera>()
        .member<bool>("isPrimary")
        .member<float>("fov")
        .member<float>("orthoSize")
        .member<float>("nearPlane")
        .member<float>("farPlane");

    // CameraLook: runtime presentation state, latched at render rate. Members
    // registered so the inspector can SHOW where a camera is aimed — the value
    // most worth seeing while debugging a controller, and previously buried
    // inside a quaternion.
    ecs.component<CameraLook>()
        .member<float>("yaw")
        .member<float>("pitch");

    // ColourGrading: colour stage B. Registered through POINTER-TO-MEMBER, which
    // takes each offset from the real layout. The plain member<T>(name) form
    // computes offsets itself — sequentially, with alignment — which is correct
    // only while registration order and types match the struct exactly, and
    // silently wrong the day someone registers a field out of order or skips
    // one. lutPath (std::string) is not registered; the scene serializer
    // carries it (reflected_serde.h's hand-written list).
    ecs.component<ColourGrading>()
        .member("exposureMode",   &ColourGrading::exposureMode)
        .member("toneMapper",     &ColourGrading::toneMapper)
        .member("exposureEV",     &ColourGrading::exposureEV)
        .member("aperture",       &ColourGrading::aperture)
        .member("shutterSeconds", &ColourGrading::shutterSeconds)
        .member("iso",            &ColourGrading::iso);

    // Spinner: a constant turn, saved like any component (core.Spinner)
    ecs.component<Spinner>()
        .member<float>("speedYaw")
        .member<float>("speedPitch");

    // RigidBody: physics simulation component
    ecs.component<RigidBody>()
        .member<float>("mass")
        .member<float>("restitution")
        .member<float>("friction")
        .member<bool>("useGravity");

    ecs.component<CharacterState>();   // by name: written by physics, never saved
    ecs.component<CollisionEvents>();  // by name: written by physics, never saved (WO-052)
    // ScriptComponent: std::string scriptPath not trivially meta-serializable.
    // Registered by name only; serialized explicitly by the scene serializer.
    ecs.component<ScriptComponent>();
    // EntityId: stable persistent identity (opaque uint64) — by name.
    ecs.component<EntityId>();
    watchStableIds(ecs);   // one entity per stable id (WO-097)
    LOG_INFO("Meta", "Component schemas registered — %d types", 11);
}

} // namespace MetaRegistry
