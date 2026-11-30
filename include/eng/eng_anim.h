/* UNSTABLE (0.x): see eng_base.h.
 *
 * eng_anim.h: the clip an animated entity plays (one with a skinned mesh and
 * an animator, as the editor authors it), from a kit's systems in a running
 * simulation.
 *
 * A clip is named by its source file's path in the project ("assets/
 * Animations/walk.fbx"). Until the entity's skeleton has loaded (models load
 * asynchronously) nothing plays and the duration is 0: ask again later. */
#ifndef ENG_ANIM_H
#define ENG_ANIM_H
#include "eng_base.h"

ENG_EXTERN_C_BEGIN

/* Plays `clip` on the entity, crossfading from what it played over
 * fade_seconds (0: at once). ENG_ERROR_NOT_FOUND when it cannot play now (no
 * animator, a clip that does not load, the skeleton not loaded yet);
 * ENG_ERROR_UNSUPPORTED with no simulation running in this world. */
ENG_API EngResult engPlayAnimation(EngWorld* world, EngEntity entity, const char* clip, float fade_seconds);
/* Whether the current clip starts again at its end. */
ENG_API EngResult engSetAnimationLooping(EngWorld* world, EngEntity entity, EngBool looping);
/* The current clip's length in seconds; 0 with none playing or nothing loaded. */
ENG_API float engGetAnimationDuration(EngWorld* world, EngEntity entity);

ENG_EXTERN_C_END
#endif /* ENG_ANIM_H */
