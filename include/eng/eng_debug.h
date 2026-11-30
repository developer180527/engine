/* UNSTABLE (0.x): see eng_base.h.
 *
 * eng_debug.h: lines and wireframes drawn into the world's views for ONE
 * frame. Queue them each frame they should show (from an UPDATE or
 * LATE_UPDATE system); the next frame starts empty. Colours are linear RGB,
 * 0 to 1. Nothing is drawn with no renderer (headless); the calls still
 * succeed. Logging is engLog (eng_engine.h). */
#ifndef ENG_DEBUG_H
#define ENG_DEBUG_H
#include "eng_base.h"

ENG_EXTERN_C_BEGIN

ENG_API EngResult engDrawLine(EngWorld* world, EngVec3 from, EngVec3 to, EngVec3 color);
ENG_API EngResult engDrawSphere(EngWorld* world, EngVec3 center, float radius, EngVec3 color);
/* An axis-aligned box. */
ENG_API EngResult engDrawBox(EngWorld* world, EngVec3 center, EngVec3 half_extents, EngVec3 color);

ENG_EXTERN_C_END
#endif /* ENG_DEBUG_H */
