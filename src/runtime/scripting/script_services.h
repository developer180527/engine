#pragma once
#include <flecs.h>
#include <cstdint>

// ── Reserved engine-service interfaces ─────────────────────────────────────
// The ScriptHost routes physics/audio calls to these. They are NULL until a
// concrete backend registers one (Jolt for physics, miniaudio for audio).
// Declared now so the scripting contract is stable: scripts may call
// Physics.applyImpulse / Audio.play today; the calls safely no-op until the
// backing service exists, and "just work" once it does — no contract change.

// Result of a world raycast. `entity` is the flecs entity id of the body hit
// (0 if nothing / unmapped). point + normal are world space; distance is along
// the ray from the origin.
struct RaycastHit {
    bool     hit       = false;
    uint64_t entity    = 0;
    float    point[3]  = {0,0,0};
    float    normal[3] = {0,0,0};
    float    distance  = 0.0f;
};

// Services take an EXPLICIT (world&, entity_t) rather than a flecs::entity.
// A flecs::entity silently bundles a world pointer; passing the bare 64-bit id
// plus the caller's world keeps a backend from depending on which world an
// entity happened to be wrapped against, and matches the C API, which already
// trades in EngineEntity ids. A backend calls world.entity(e) only where it
// needs component access. (Audio takes no entity — its interface is unchanged.)
// What an entity can play now.
enum class AnimState {
    None,      // no animated model, and none coming
    Loading,   // its model has not loaded yet
    Idle,      // loaded, with no clip ever given to it
    Animated
};
struct IAnimService {
    virtual ~IAnimService() = default;
    virtual AnimState state(flecs::world& w, flecs::entity_t e) const = 0;
    virtual bool  play(flecs::world& w, flecs::entity_t e, const char* clipPath, float fade) = 0;
    virtual void  setSpeed(flecs::world& w, flecs::entity_t e, float s)        = 0;
    virtual void  setLooping(flecs::world& w, flecs::entity_t e, bool loop)    = 0;
    virtual void  setPlaying(flecs::world& w, flecs::entity_t e, bool playing) = 0;
    virtual bool  isPlaying(flecs::world& w, flecs::entity_t e) const          = 0;
    virtual float time(flecs::world& w, flecs::entity_t e) const               = 0;
    virtual float duration(flecs::world& w, flecs::entity_t e) const           = 0;
};

struct IPhysicsService {
    virtual ~IPhysicsService() = default;
    virtual void applyImpulse(flecs::world& w, flecs::entity_t e, float x, float y, float z)    = 0;
    virtual void setVelocity (flecs::world& w, flecs::entity_t e, float x, float y, float z)    = 0;
    virtual bool getVelocity (flecs::world& w, flecs::entity_t e, float& x, float& y, float& z) = 0;
    virtual RaycastHit raycast(float ox, float oy, float oz,
                               float dx, float dy, float dz, float maxDist)      = 0;

    // Character controller (default no-op so non-Jolt backends compile as-is)
    virtual void charMove (flecs::world& /*w*/, flecs::entity_t /*e*/, float /*vx*/, float /*vz*/) {}
    virtual void charJump (flecs::world& /*w*/, flecs::entity_t /*e*/, float /*speed*/)            {}
    virtual bool charIsGrounded(flecs::world& /*w*/, flecs::entity_t /*e*/)                        { return false; }

    // ── Teleport: the pose change gameplay IS allowed to make ───────────────
    // A gameplay write to a dynamic body's Transform is silently discarded —
    // writeBackTransforms overwrites it from the body at the end of every step
    // (BUG-0057). It has to be, because two authorities over one pose is the
    // defect this whole architecture exists to remove. So the answer is not to
    // let the write through, it is to give the intent a name.
    //
    // Teleport is ATOMIC where a Transform write is not: the body's pose, the
    // ECS Transform and the interpolation history all move together, and
    // VELOCITY IS CLEARED — a body that reappears across the map carrying the
    // momentum it had before is the classic teleport bug. Returns false when
    // the entity has no body this backend owns.
    virtual bool teleport(flecs::world& /*w*/, flecs::entity_t /*e*/,
                          float /*x*/, float /*y*/, float /*z*/,
                          const float* /*quatXYZW, or null to keep rotation*/) {
        return false;
    }
};

struct IAudioService {
    virtual ~IAudioService() = default;
    virtual uint32_t play  (const char* path)                                    = 0;
    virtual uint32_t playAt(const char* path, float x, float y, float z)         = 0;
    virtual void     stop  (uint32_t handle)                                     = 0;
};

// Game-world singleton: lets the script backend locate the active physics
// service without a compile-time dependency on the physics plugin. The physics
// backend publishes itself here on simulation start.
struct PhysicsServiceRef { IPhysicsService* svc = nullptr; };
struct AudioServiceRef   { IAudioService*   svc = nullptr; };
