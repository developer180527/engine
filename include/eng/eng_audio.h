/* UNSTABLE (0.x): see eng_base.h.
 *
 * eng_audio.h: one-shot sounds, from a kit's systems in a running simulation.
 *
 * `path` is the sound file's, as the project's assets name it. A host with no
 * audio plays nothing: the call succeeds and the sound is 0, so gameplay code
 * runs the same with sound or without (headless, a server, a test). */
#ifndef ENG_AUDIO_H
#define ENG_AUDIO_H
#include "eng_base.h"

ENG_EXTERN_C_BEGIN

/* A playing sound; 0 is none. */
typedef uint32_t EngSound;

/* Plays `path` once, not placed in the world (a UI click, the player's own
 * gun). out_or_null gets the sound, 0 when nothing plays.
 * ENG_ERROR_UNSUPPORTED with no simulation running in this world. */
ENG_API EngResult engPlaySound(EngWorld* world, const char* path, EngSound* out_or_null);
/* The same, heard from `position` in the world. */
ENG_API EngResult engPlaySoundAt(EngWorld* world, const char* path, EngVec3 position, EngSound* out_or_null);
/* Stops it. A sound that has ended, or 0, is not an error. */
ENG_API EngResult engStopSound(EngWorld* world, EngSound sound);

ENG_EXTERN_C_END
#endif /* ENG_AUDIO_H */
