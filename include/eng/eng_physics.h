/* UNSTABLE (0.x): see eng_base.h.
 *
 * eng_physics.h: asking the simulation, and steering characters.
 *
 * What a kit needs beyond the world's components: a ray's first hit, and a
 * character's walk and jump. A character's capsule is core.CharacterController
 * (its `grounded` is written each step); a body's pose is core.Transform.
 * The physics provider behind them is the project's (DR-0038); with
 * "physics": "none", every ray misses and a character does not move. */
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
 * direction misses. */
ENG_API EngResult engRaycast(EngWorld* world, const EngRay* rays, uint32_t count, EngRayHit* hits);

/* A character's walk this step, in world units a second on the ground plane.
 * Contributions add up: two systems steering one character this step both
 * count. The entity must have core.CharacterController (ENG_ERROR_REFUSED). */
ENG_API EngResult engMoveCharacter(EngWorld* world, EngEntity character, float vx, float vz);
/* An upward speed, applied if the character is grounded. Same refusal. */
ENG_API EngResult engJumpCharacter(EngWorld* world, EngEntity character, float speed);

ENG_EXTERN_C_END
#endif /* ENG_PHYSICS_H */
