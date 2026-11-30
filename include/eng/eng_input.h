/* UNSTABLE (0.x): see eng_base.h.
 *
 * eng_input.h: gameplay reads ACTIONS, never keys or devices. The project's
 * input.json binds devices to actions (contexts, axes, scales); a kit asks
 * for an action by the name it has there.
 *
 * Every call takes the world, the one handle a kit in a project has
 * (eng_module.h: on_load gets no engine there). This is the LIVE device,
 * read where the call is made: code built on it does not replay. Replayable
 * intents are a later version (docs/plans/engine-api.md §5).
 *
 * With no input (a headless program, a test), every action reads as up and
 * at rest, and the look delta is zero. */
#ifndef ENG_INPUT_H
#define ENG_INPUT_H
#include "eng_base.h"

ENG_EXTERN_C_BEGIN

typedef struct EngActionState {
    uint32_t struct_size;  /* set by the caller */
    EngBool held;          /* down this step */
    EngBool pressed;       /* went down this step */
    EngBool released;      /* went up this step */
    float x, y;            /* an axis action's value; x alone for one axis, 0 for a button */
} EngActionState;
/* An action input.json does not name reads as up and at rest: a kit cannot
 * tell it from one nobody is pressing, as with the old table. */
ENG_API EngResult engGetActionState(EngWorld* world, const char* action, EngActionState* out);

/* The mouse's movement since the last call, in raw counts (apply your own
 * sensitivity). Drained on read: one reader, the camera, once a frame. */
ENG_API EngResult engReadLookDelta(EngWorld* world, float* out_dx, float* out_dy);

/* Mouse-look capture: the cursor hidden and held. A no-op with no window. */
ENG_API EngResult engSetCursorCaptured(EngWorld* world, EngBool captured);
ENG_API EngBool engIsCursorCaptured(EngWorld* world);

ENG_EXTERN_C_END
#endif /* ENG_INPUT_H */
