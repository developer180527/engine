/* UNSTABLE (0.x): see eng_base.h.
 *
 * eng_anim.h: the clip an animated entity plays (one with a skinned mesh and
 * an animator, as the editor authors it), from a kit's systems in a running
 * simulation.
 *
 * A clip is named by its source file's path in the project ("assets/
 * Animations/walk.fbx"). Every call here answers:
 *   ENG_NOT_READY          the entity's model is still loading: ask later
 *   ENG_ERROR_NOT_FOUND    it has no animated model, or the model or the clip
 *                          failed to load: asking again will not help
 *   ENG_ERROR_UNSUPPORTED  no simulation is running in this world */
#ifndef ENG_ANIM_H
#define ENG_ANIM_H
#include "eng_base.h"

ENG_EXTERN_C_BEGIN

/* Plays `clip` on the entity, crossfading from what it played over
 * fade_seconds (0: at once). */
ENG_API EngResult engPlayAnimation(EngWorld* world, EngEntity entity, const char* clip, float fade_seconds);
/* Whether the current clip starts again at its end. With no clip playing,
 * ENG_ERROR_NOT_FOUND. */
ENG_API EngResult engSetAnimationLooping(EngWorld* world, EngEntity entity, EngBool looping);
/* The current clip's length. With no clip playing, ENG_ERROR_NOT_FOUND;
 * *out_seconds is 0 whenever it is not ENG_OK. */
ENG_API EngResult engGetAnimationDuration(EngWorld* world, EngEntity entity, float* out_seconds);

ENG_EXTERN_C_END
#endif /* ENG_ANIM_H */
