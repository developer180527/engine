#pragma once
/* ── EnginePhysicsProviderV1 — physics, replaceable behind a C table ─────────
 *
 * The contract a physics engine implements: Jolt (the default), the null
 * provider, and the intended others (PhysX, Havok, Rapier through Rust).
 * DR-0038; docs/architecture/provider-abi.md §2 and §4.2.
 *
 * ── The one decision everything else follows from ────────────────────────────
 * THE PROVIDER NEVER SEES THE WORLD. The engine owns the sync with the ECS,
 * once, for every provider: which entities have bodies, spawning and
 * despawning them, refusing a parented body, writing awake bodies' poses back
 * as marked writes, publishing CollisionEvents without archetype churn, and the
 * deterministic order of contacts. The provider gets bodies as descriptions
 * and hands back poses and contacts as arrays.
 *
 * ── The per-step waist ───────────────────────────────────────────────────────
 * Per substep the engine makes these calls:
 *   writeBodies(kinematic targets, velocities, impulses, teleports)   then
 *   step(dt)                                                           then
 *   readContacts only the contacts that began or ended (WO-052: so the
 *                engine knows which substep made each)
 * and after the substeps, once:
 *   readBodies   only the dynamic bodies whose pose may have changed
 * A 5 000-body scene with 200 awake costs 200 rows (provider-abi.md rule 3).
 *
 * ── ABI rules ────────────────────────────────────────────────────────────────
 *   * Fixed-width types only: no bool, no size_t, no plain enum, no C++ type.
 *   * A struct passed by pointer carries structSize and only grows at the end.
 *     The reader uses what fits: a provider reading an engine's shorter struct
 *     treats the missing tail as zero; a provider writing an out-struct writes
 *     only what the engine's structSize allows.
 *   * Array rows carry no structSize: the stride is passed once per call, and
 *     both sides walk by it, never by their own sizeof, and ignore trailing
 *     bytes they do not know.
 *   * Handles, never pointers: opaque uint64_t, 0 is "none", and a stale one is
 *     a refused lookup (ENGINE_PHYSICS_E_NOT_FOUND), never a crash.
 *   * Nothing escapes: no exception, no panic, no longjmp across any call.
 *   * Every call is made from one thread at a time, the engine's simulation
 *     thread. The provider may use the engine's workers (host services) inside
 *     a call, and must be done with them when the call returns.
 *   * "Unsupported" is a normal answer: ENGINE_PHYSICS_E_UNSUPPORTED leaves the
 *     engine working with the feature absent.
 */
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ENGINE_PHYSICS_PROVIDER_V 1

/* The symbol a provider module exports, returning a static table. */
#define ENGINE_PHYSICS_PROVIDER_ENTRY "enginePhysicsProviderV1"

/* ── Results ─────────────────────────────────────────────────────────────── */
typedef int32_t EnginePhysicsResult;
#define ENGINE_PHYSICS_OK              0
#define ENGINE_PHYSICS_E_INVALID      -1   /* a bad argument: NULL, a bad size, an unknown op */
#define ENGINE_PHYSICS_E_UNSUPPORTED  -2   /* this provider does not do that */
#define ENGINE_PHYSICS_E_OUT_OF_MEMORY -3
#define ENGINE_PHYSICS_E_NOT_FOUND    -4   /* a handle that is not (or no longer) the provider's */
#define ENGINE_PHYSICS_E_FULL         -5   /* at the provider's ceiling: refused, nothing changed */

/* ── Handles ─────────────────────────────────────────────────────────────── */
typedef uint64_t EnginePhysicsBodyId;       /* 0: none */
typedef uint64_t EnginePhysicsCharacterId;  /* 0: none */

/* ── Capabilities (EnginePhysicsProviderV1::caps) ────────────────────────── */
/* Two runs that make the same calls in the same order get the same results,
 * bit for bit, on the same build and machine. Lockstep and replay need it. */
#define ENGINE_PHYSICS_CAP_DETERMINISTIC  (1u << 0)
/* The character group below is implemented. */
#define ENGINE_PHYSICS_CAP_CHARACTERS     (1u << 1)
/* Bodies move: the null provider keeps them and never steps them. */
#define ENGINE_PHYSICS_CAP_SIMULATES      (1u << 2)
/* ENGINE_PHYSICS_BODY_F_SENSOR is honoured (WO-126). A provider without it
 * makes a sensor an ordinary body: one that collides. */
#define ENGINE_PHYSICS_CAP_SENSORS        (1u << 3)

/* ── Host services: everything the provider may use of the engine's ──────── */
/* Not null, and it outlives the instance. A provider that brings its own
 * thread pool oversubscribes the cores; one that calls malloc is invisible to
 * the engine's memory budget. */
typedef struct EnginePhysicsHostServices {
    uint32_t structSize;
    uint32_t _reserved;
    void*    userData;   /* passed back to every callback */
    /* Tagged as physics memory. alignment is a power of two. NULL on failure. */
    void*    (*alloc)(void* userData, uint64_t byteCount, uint64_t alignment);
    void*    (*realloc)(void* userData, void* ptr, uint64_t byteCount, uint64_t alignment);
    void     (*free)(void* userData, void* ptr);
    /* Runs fn(ctx) on the engine's job pool, fire and forget. IT MAY RUN INLINE,
     * on the calling thread, before submit returns (a full queue, or a pool of
     * one): a provider must not hold a lock submit's fn also takes. */
    void     (*submit)(void* userData, const char* name, void (*fn)(void* ctx), void* ctx);
    uint32_t (*workerCount)(void* userData);
    /* level: 0 info, 1 warning, 2 error. msg is one line, UTF-8. */
    void     (*log)(void* userData, uint32_t level, const char* msg);
} EnginePhysicsHostServices;

typedef struct EnginePhysicsDesc {
    uint32_t structSize;
    float    gravity[3];   /* m/s^2; the engine passes {0, -9.81, 0} */
    /* What the engine is about to create (a scene's bodies at Play), so a
     * provider that sizes its world can size it once. Hints: 0 is none,
     * allocation still waits for the first body, and more may come. */
    uint32_t bodiesHint;
    uint32_t movableHint;  /* dynamic + kinematic bodies, and characters */
} EnginePhysicsDesc;

/* ── Bodies ──────────────────────────────────────────────────────────────── */
#define ENGINE_PHYSICS_MOTION_STATIC     0u
#define ENGINE_PHYSICS_MOTION_KINEMATIC  1u   /* moved by MOVE_KINEMATIC targets, never by forces */
#define ENGINE_PHYSICS_MOTION_DYNAMIC    2u

#define ENGINE_PHYSICS_SHAPE_BOX      0u   /* halfExtent */
#define ENGINE_PHYSICS_SHAPE_SPHERE   1u   /* radius */
#define ENGINE_PHYSICS_SHAPE_CAPSULE  2u   /* radius, halfHeight of the cylinder, along y */

/* Created asleep: the body starts inactive (a static always is). */
#define ENGINE_PHYSICS_BODY_F_START_ASLEEP  (1u << 0)
/* A sensor (WO-126): nothing collides with it, rays pass through it, and it
 * pushes nothing. Each movable body or character that comes to overlap it is
 * a contact that begins (userA the sensor, userB the other, point the
 * other's position, normal and speed zero), and one that ends when it no
 * longer does, asleep or not. Static bodies and other sensors are not
 * reported. Something destroyed while inside ends silently, as a destroyed
 * body's contacts do. */
#define ENGINE_PHYSICS_BODY_F_SENSOR        (1u << 1)

typedef struct EnginePhysicsBodyDesc {
    uint32_t structSize;
    uint32_t motion;          /* ENGINE_PHYSICS_MOTION_* */
    uint32_t shape;           /* ENGINE_PHYSICS_SHAPE_*; already scaled by the engine */
    uint32_t flags;           /* ENGINE_PHYSICS_BODY_F_* */
    float    halfExtent[3];
    float    radius;
    float    halfHeight;
    float    mass;            /* kg, dynamic only */
    float    restitution;
    float    friction;
    float    gravityFactor;   /* 0: no gravity */
    float    position[3];     /* world space */
    float    rotation[4];     /* x, y, z, w; world space */
    uint64_t userId;          /* the engine's id for it, handed back in every row */
    float    center[3];       /* appended (WO-124): the shape's middle in the body's
                                 own frame, already scaled; the pose stays the origin */
} EnginePhysicsBodyDesc;

/* One row of writeBodies. */
#define ENGINE_PHYSICS_WRITE_MOVE_KINEMATIC 1u  /* position, rotation: reached by the end of the next step, with a real velocity */
#define ENGINE_PHYSICS_WRITE_SET_VELOCITY   2u  /* vector: linear velocity; wakes the body */
#define ENGINE_PHYSICS_WRITE_ADD_IMPULSE    3u  /* vector: N s, at the centre of mass; wakes the body */
#define ENGINE_PHYSICS_WRITE_TELEPORT       4u  /* position, rotation: set at once, velocities zeroed, woken */
typedef struct EnginePhysicsBodyWrite {
    EnginePhysicsBodyId body;
    uint32_t op;              /* ENGINE_PHYSICS_WRITE_* */
    uint32_t _reserved;
    float    position[3];
    float    rotation[4];
    float    vector[3];
} EnginePhysicsBodyWrite;

/* One row of readBodies and getBodyState. */
#define ENGINE_PHYSICS_STATE_F_ACTIVE  (1u << 0)   /* awake */
typedef struct EnginePhysicsBodyState {
    EnginePhysicsBodyId body;
    uint64_t userId;
    float    position[3];
    float    rotation[4];
    float    linearVelocity[3];
    float    angularVelocity[3];
    uint32_t flags;           /* ENGINE_PHYSICS_STATE_F_* */
} EnginePhysicsBodyState;

/* readBodies: every dynamic body, not only the moved ones. */
#define ENGINE_PHYSICS_READ_ALL  (1u << 0)

/* One row of readContacts: the pair, by the engine's ids, and whether the
 * contact began or ended. A contact that persists is not reported.
 *
 * The row grew once, by adding (WO-052): point, normal and speed. A reader
 * passing the first size (ENGINE_PHYSICS_CONTACT_SIZE_V1) gets the first four
 * fields; a provider that predates them writes only those, and a reader that
 * zeroed its rows sees zero there. */
typedef struct EnginePhysicsContact {
    uint64_t userA;
    uint64_t userB;
    uint32_t began;           /* 1: began, 0: ended */
    uint32_t _reserved;
    /* On a begin; zero on an end. World space. */
    float point[3];           /* where they touch */
    float normal[3];          /* unit, pointing from A towards B */
    float speed;              /* how fast A and B approached along normal; >= 0 */
    uint32_t _reserved2;
} EnginePhysicsContact;
#define ENGINE_PHYSICS_CONTACT_SIZE_V1 24u

/* ── Queries ─────────────────────────────────────────────────────────────── */
typedef struct EnginePhysicsRay {
    float origin[3];
    float direction[3];       /* any length but zero; normalised by the provider */
    float maxDistance;
} EnginePhysicsRay;
/* A ray stops at a character's capsule as at a body: then character is its
 * handle, body is 0 and userId is the character's. A provider whose rays pass
 * through characters leaves character 0. */
typedef struct EnginePhysicsRayHit {
    EnginePhysicsBodyId body; /* body and character both 0: no hit (and every other field is zero) */
    uint64_t userId;
    float    distance;
    float    point[3];
    float    normal[3];
    uint32_t _reserved;
    EnginePhysicsCharacterId character;   /* appended (WO-124): what was hit, if a character */
} EnginePhysicsRayHit;

/* World-space bounds, for debug drawing. */
typedef struct EnginePhysicsBounds {
    uint64_t userId;
    float    min[3];
    float    max[3];
    uint32_t flags;           /* ENGINE_PHYSICS_STATE_F_ACTIVE */
} EnginePhysicsBounds;

/* ── Characters: optional (ENGINE_PHYSICS_CAP_CHARACTERS) ────────────────── */
/* A character controller is a gameplay opinion (step height, slope limit) that
 * every physics engine models differently, so it is a group of its own: a
 * provider without one leaves these NULL, and the engine runs without
 * characters. The reference point is the FEET; the engine converts. Stepped
 * inside step(), after the bodies. */
typedef struct EnginePhysicsCharacterDesc {
    uint32_t structSize;
    float    radius;
    float    height;          /* total, hemispheres included */
    float    maxSlopeDeg;
    float    stepHeight;
    float    mass;
    float    gravityScale;
    float    position[3];     /* feet, world space */
    uint64_t userId;
} EnginePhysicsCharacterDesc;

#define ENGINE_PHYSICS_CHAR_SET_MOVE     1u   /* vector[0], vector[2]: horizontal velocity, kept until changed */
#define ENGINE_PHYSICS_CHAR_JUMP         2u   /* vector[1]: upward speed, only when grounded */
#define ENGINE_PHYSICS_CHAR_SET_ROTATION 3u   /* vector: x, y, z, w; only the turn about up is kept */
#define ENGINE_PHYSICS_CHAR_TELEPORT     4u   /* vector[0..2]: feet; velocity and any fall zeroed */
typedef struct EnginePhysicsCharacterWrite {
    EnginePhysicsCharacterId character;
    uint32_t op;              /* ENGINE_PHYSICS_CHAR_* */
    uint32_t _reserved;
    float    vector[4];
} EnginePhysicsCharacterWrite;

#define ENGINE_PHYSICS_CHAR_F_GROUNDED (1u << 0)
typedef struct EnginePhysicsCharacterState {
    EnginePhysicsCharacterId character;
    uint64_t userId;
    float    position[3];     /* feet */
    float    rotation[4];     /* what the character actually holds */
    uint32_t flags;           /* ENGINE_PHYSICS_CHAR_F_* */
} EnginePhysicsCharacterState;

/* ── Diagnostics: an out-struct, the engine sets structSize ──────────────── */
typedef struct EnginePhysicsStats {
    uint32_t structSize;
    uint32_t bodies;
    uint32_t activeBodies;
    uint32_t characters;
    /* What the world is sized for now (0 before any content). */
    uint32_t capacityBodies;
    uint32_t capacityPairs;
    uint32_t capacityConstraints;
    uint32_t rebuilds;        /* times the world was grown */
    uint64_t overflowSteps;   /* steps that dropped contacts at a full cache */
} EnginePhysicsStats;

/* ── The table ───────────────────────────────────────────────────────────── */
typedef struct EnginePhysicsProviderV1 {
    uint32_t    structSize;
    uint32_t    version;      /* ENGINE_PHYSICS_PROVIDER_V */
    const char* name;         /* "jolt", "none" */
    uint32_t    caps;         /* ENGINE_PHYSICS_CAP_* */
    uint32_t    _reserved;

    EnginePhysicsResult (*create)(const EnginePhysicsDesc* desc, const EnginePhysicsHostServices* host,
                                  void** outSelf);
    void (*destroy)(void* self);

    /* Bodies are added and removed in the order of these calls, and a
     * deterministic provider depends on that order only. */
    EnginePhysicsResult (*createBody)(void* self, const EnginePhysicsBodyDesc* desc,
                                      EnginePhysicsBodyId* outBody);
    EnginePhysicsResult (*destroyBody)(void* self, EnginePhysicsBodyId body);

    /* Rows apply in order. A row naming an unknown body is skipped and counted
     * in the result (E_NOT_FOUND when any was); the others still apply. */
    EnginePhysicsResult (*writeBodies)(void* self, const EnginePhysicsBodyWrite* rows,
                                       uint32_t count, uint32_t stride);
    /* One step of dt seconds, characters included. A step that dropped
     * contacts at a full cache still returns OK; overflowSteps counts it. */
    EnginePhysicsResult (*step)(void* self, float dt);

    /* Dynamic bodies whose pose may have changed since the last readBodies
     * (a body not returned has not moved), or with ENGINE_PHYSICS_READ_ALL
     * every dynamic body. Writes at most max rows and returns how many were
     * written; call again until it returns fewer than max: a pass is paged,
     * each call continuing where the last stopped, and a short page ends it.
     * In body order. */
    uint32_t (*readBodies)(void* self, uint32_t flags, EnginePhysicsBodyState* out,
                           uint32_t max, uint32_t stride);
    /* Contacts that began or ended since the last read, never one twice, in
     * no particular order (the engine sorts). Same paging as readBodies. A
     * stride below ENGINE_PHYSICS_CONTACT_SIZE_V1 reads nothing; a provider
     * writes min(stride, its row) bytes of each row. */
    uint32_t (*readContacts)(void* self, EnginePhysicsContact* out, uint32_t max, uint32_t stride);

    /* The state of the given bodies, one row each; an unknown body's row has
     * body 0. */
    EnginePhysicsResult (*getBodyState)(void* self, const EnginePhysicsBodyId* bodies, uint32_t count,
                                        EnginePhysicsBodyState* out, uint32_t stride);
    /* Nearest hit per ray, one row each, against every body. */
    EnginePhysicsResult (*raycast)(void* self, const EnginePhysicsRay* rays, uint32_t count,
                                   uint32_t rayStride, EnginePhysicsRayHit* hits, uint32_t hitStride);
    /* Every body's bounds; same paging as readBodies. */
    uint32_t (*readBounds)(void* self, EnginePhysicsBounds* out, uint32_t max, uint32_t stride);

    void (*getStats)(void* self, EnginePhysicsStats* out);
    /* The one escape hatch: a provider-defined parameter, forwarded uninterpreted.
     * object 0 is the provider itself. */
    EnginePhysicsResult (*setParam)(void* self, uint64_t object, uint32_t nameHash, double value);

    /* The character group: all NULL without ENGINE_PHYSICS_CAP_CHARACTERS. */
    EnginePhysicsResult (*createCharacter)(void* self, const EnginePhysicsCharacterDesc* desc,
                                           EnginePhysicsCharacterId* outCharacter);
    EnginePhysicsResult (*destroyCharacter)(void* self, EnginePhysicsCharacterId character);
    EnginePhysicsResult (*writeCharacters)(void* self, const EnginePhysicsCharacterWrite* rows,
                                           uint32_t count, uint32_t stride);
    /* Every character, in creation order; same paging as readBodies. */
    uint32_t (*readCharacters)(void* self, EnginePhysicsCharacterState* out, uint32_t max, uint32_t stride);
} EnginePhysicsProviderV1;

/* The providers built into the engine. Each returns a static table. */
const EnginePhysicsProviderV1* enginePhysicsJoltProvider(void);
const EnginePhysicsProviderV1* enginePhysicsNullProvider(void);

#ifdef __cplusplus
}  /* extern "C" */
#endif
