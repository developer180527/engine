/* UNSTABLE (0.x): see eng_base.h.
 *
 * eng_physics.h: asking the simulation, and steering characters.
 *
 * What a kit needs beyond the world's components: a ray's first hit, the
 * contacts that began and ended, and a character's walk and jump. A
 * character's capsule is core.CharacterController, and whether it stands on
 * something core.CharacterState; a body's pose is core.Transform.
 * The physics provider behind them is the project's (DR-0038); with
 * "physics": "none", every ray misses, nothing touches and a character does
 * not move. */
#ifndef ENG_PHYSICS_H
#define ENG_PHYSICS_H
#include "eng_base.h"

ENG_EXTERN_C_BEGIN

/* 28 bytes. direction need not be unit length; it is normalised. */
typedef struct EngRay {
    EngVec3 origin;
    EngVec3 direction;
    float max_distance;
} EngRay;
/* 40 bytes. All zero when hit is ENG_FALSE. */
typedef struct EngRayHit {
    EngEntity entity;  /* what was hit; 0 for a body with no entity */
    EngVec3 point;
    EngVec3 normal;
    float distance;
    EngBool hit;
} EngRayHit;
/* count rays, count hits: hits[i] answers rays[i]. A ray of zero length or
 * direction misses. ENG_ERROR_INVALID_ARGUMENT, and no ray cast, when any has
 * a NaN or an infinity. */
ENG_API EngResult engRaycast(EngWorld* world, const EngRay* rays, uint32_t count, EngRayHit* hits);

/* ── Contacts ──
 * Each physics step the engine records the contacts that began and the ones
 * that ended (one that persists is not reported). Each is recorded twice,
 * once from each side, and the records are sorted by self: one entity's are
 * contiguous, in step order, an end before a begin within a step. The same
 * calls in the same order give the same records, in the same order.
 *
 * Read them in POST_PHYSICS: it sees each step's own records, once.
 * FIXED_UPDATE runs before each physics step, so it sees the previous
 * step's records: every step's, exactly once, one step late
 * (core.CollisionEvents.tick is that step's EngSystemContext.tick). UPDATE
 * and LATE_UPDATE run once a frame and see only its last step's, so a frame
 * that caught up several steps loses the others there.
 * core.CollisionEvents (eng_components.h) is an entity's counts.
 *
 * A sensor (core.RigidBody's sensor) stops nothing: what comes to overlap it
 * begins, and ends when it no longer does, asleep or not. On its begin, point
 * is the other's position, normal and speed zero. */
typedef uint32_t EngContactKind;
enum { ENG_CONTACT_ENDED = 0, ENG_CONTACT_BEGAN = 1 };
/* 48 bytes. */
typedef struct EngContact {
    EngEntity self;
    EngEntity other;     /* may have been destroyed since: check before use */
    /* On a begin; zero on an end. World space. */
    EngVec3 point;       /* where they touch */
    EngVec3 normal;      /* unit, pointing from self towards other */
    float speed;         /* how fast they approached along normal; >= 0 */
    EngContactKind kind;
} EngContact;
/* The last physics step's records, all of them. *out is valid until the next
 * physics step, and NULL when *count is 0. */
ENG_API EngResult engGetContacts(EngWorld* world, const EngContact** out, uint32_t* count);
/* One entity's records from the last physics step: the slice of
 * engGetContacts its core.CollisionEvents names. Zero records for an entity
 * that touched nothing. Same lifetime. */
ENG_API EngResult engGetEntityContacts(EngWorld* world, EngEntity entity, const EngContact** out, uint32_t* count);

/* A character's walk this step, in world units a second on the ground plane.
 * Contributions add up: two systems steering one character this step both
 * count. The entity must have core.CharacterController, and it must be
 * FIXED_UPDATE: ENG_ERROR_REFUSED otherwise, as for engJumpCharacter. */
ENG_API EngResult engMoveCharacter(EngWorld* world, EngEntity character, float vx, float vz);
/* An upward speed, applied if the character is grounded. Same refusal. */
ENG_API EngResult engJumpCharacter(EngWorld* world, EngEntity character, float speed);

/* A body's velocity, in world units a second, and an impulse added to it.
 * Ordered with the step's other commands: a read later in the same update
 * sees the value from before. An entity with no body is not an error: there
 * is nothing to move. */
ENG_API EngResult engSetVelocity(EngWorld* world, EngEntity entity, EngVec3 velocity);
ENG_API EngResult engApplyImpulse(EngWorld* world, EngEntity entity, EngVec3 impulse);
/* Moves an entity to `position`, its body too, with its velocity cleared: the
 * way to move what physics owns (writing core.Transform there does nothing,
 * the step writes it back). An entity with no body just has its Transform set.
 * ENG_ERROR_REFUSED for an entity the engine keeps. */
ENG_API EngResult engTeleport(EngWorld* world, EngEntity entity, EngVec3 position);

ENG_EXTERN_C_END
#endif /* ENG_PHYSICS_H */
