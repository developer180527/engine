#pragma once
#include <cstdint>
#include <bx/math.h>

enum class PhysicsBodyType { Static, Kinematic, Dynamic };
enum class PhysicsShape    { Box, Sphere, Capsule };

// ── RigidBody ──────────────────────────────────────────────────────────────
// Add to any entity to make it participate in physics simulation.
// JoltPlugin reads this on onSimulationStart() and creates a Jolt body.
// During simulation, Transform is written back from Jolt every frame
// for Dynamic and Kinematic bodies.
struct RigidBody {
    // The MEANING of this component in the kit ABI (WO-051). Bump it when the same
    // bytes start to mean something else, and add a note to docs/guides/kit-abi-revisions.md.
    // 1 (WO-124): fitToMesh took a padding byte and center was appended.
    // 2 (WO-126): sensor took the next padding byte.
    static constexpr uint32_t kAbiRevision = 2;

    PhysicsBodyType bodyType    = PhysicsBodyType::Dynamic;
    PhysicsShape    shape       = PhysicsShape::Box;
    float           mass        = 1.0f;
    float           restitution = 0.3f;
    float           friction    = 0.6f;
    bool            useGravity  = true;
    // Sized from the entity's own mesh (MeshRenderer) when the body is made:
    // halfExtent, radius, halfHeight and center are then written with what
    // was found. Off, or with no mesh bounds, the sizes below are used as set.
    // A new body fits; a saved one with no "fitToMesh" does not (scene format).
    bool            fitToMesh   = true;
    // A trigger volume (WO-126): nothing collides with it, and what enters
    // and leaves it is reported as contacts (CollisionEvents, engGetContacts).
    // Taken from padding: a zero-filled struct is not one.
    bool            sensor      = false;
    // Box: half-extents on each axis
    // Sphere: only radius used
    // Capsule: radius + halfHeight used
    bx::Vec3        halfExtent  = {0.5f, 0.5f, 0.5f};
    float           radius      = 0.5f;
    float           halfHeight  = 0.5f;
    // Appended (WO-124): the shape's middle, from the entity's origin, before
    // its scale. A mesh whose pivot is at its feet has its middle above it.
    bx::Vec3        center      = {0.0f, 0.0f, 0.0f};
};

// The shape that fits a mesh's local bounds, in the body's own shape: a box
// is the bounds; a sphere holds them; an upright capsule is as wide as the
// widest side and as tall as the bounds. False (and rb untouched) for bounds
// that are empty or not finite.
inline bool fitRigidBodyToBounds(RigidBody& rb, const bx::Vec3& lo, const bx::Vec3& hi) {
    const float v[6] = {lo.x, lo.y, lo.z, hi.x, hi.y, hi.z};
    for (float f : v) if (!(f > -1e9f && f < 1e9f)) return false;
    const bx::Vec3 half = {(hi.x - lo.x) * 0.5f, (hi.y - lo.y) * 0.5f, (hi.z - lo.z) * 0.5f};
    if (half.x < 0 || half.y < 0 || half.z < 0) return false;
    constexpr float kThin = 0.005f;   // a plane's bounds have no depth; a shape must
    const auto atLeast = [](float f) { return f > kThin ? f : kThin; };
    switch (rb.shape) {
    case PhysicsShape::Sphere: {
        const float r = half.x > half.y ? (half.x > half.z ? half.x : half.z) : (half.y > half.z ? half.y : half.z);
        rb.radius = atLeast(r);
        break;
    }
    case PhysicsShape::Capsule: {
        const float r = atLeast(half.x > half.z ? half.x : half.z);
        rb.radius = r;
        rb.halfHeight = half.y > r ? half.y - r : 0.0f;
        break;
    }
    default:
        rb.halfExtent = {atLeast(half.x), atLeast(half.y), atLeast(half.z)};
        break;
    }
    rb.center = {(lo.x + hi.x) * 0.5f, (lo.y + hi.y) * 0.5f, (lo.z + hi.z) * 0.5f};
    return true;
}
