/* UNSTABLE (0.x): see eng_base.h.
 *
 * eng_input.h: gameplay reads ACTIONS, never keys or devices. The project's
 * input.json binds devices to actions (contexts, axes, scales); a kit asks
 * for an action by the name it has there. A program with no project has the
 * defaults a new input.json gets: Fire, Aim, Jump, Sprint, Interact, Reload,
 * ToggleCursor, Move (WASD), Look (the mouse) and Zoom (the wheel).
 *
 * Every call takes the world, the one handle a kit in a project has
 * (eng_module.h: on_load gets no engine there).
 *
 * Two ways to read input:
 *   an INTENT    recorded with each step. A replay gives back the same one, so
 *                code that changes the simulation should read it.
 *   the DEVICE   the player's input now, in a replay too. For what does not
 *                change the simulation: cameras, menus, effects.
 *
 * With no input (a headless program, a test), every action reads as up and
 * at rest, and the look is zero. */
#ifndef ENG_INPUT_H
#define ENG_INPUT_H
#include "eng_base.h"

ENG_EXTERN_C_BEGIN

/* ---- Intents ------------------------------------------------------------- */
/* What one entity was asked to do this step. */
typedef struct EngIntent {
    uint32_t struct_size;   /* set by the caller */
    float move_x, move_y;   /* the axis action "Move" */
    float look_dx, look_dy; /* the step's mouse movement, in raw counts */
    uint32_t held;          /* one bit an action, from engDeclareIntentAction: */
    uint32_t pressed;       /*   down, went down, went up, this step */
    uint32_t released;
} EngIntent;
/* Puts an action of input.json into intents; *out_bit is its bit (1, 2, 4...).
 * The same name gives the same bit. At most 32 a session (ENG_ERROR_REFUSED).
 * Call it when the world starts (on_world_start): a recording knows the list
 * as it was then. ENG_ERROR_UNSUPPORTED: no simulation is running. */
ENG_API EngResult engDeclareIntentAction(EngWorld* world, const char* action, uint32_t* out_bit);
/* The entity this machine's player controls: each step its intent is made from
 * the device. One a world; 0 is nobody. Gives the entity a stable id. Name it
 * when the world starts, or a step after that. */
ENG_API EngResult engSetLocalController(EngWorld* world, EngEntity entity);
/* The entity's intent, in FIXED_UPDATE and POST_PHYSICS. ENG_ERROR_NOT_FOUND,
 * with *out cleared, when it has none: nobody controls it, or no step is
 * running. */
ENG_API EngResult engGetIntent(EngWorld* world, EngEntity entity, EngIntent* out);

/* ---- The device ---------------------------------------------------------- */
/* In FIXED_UPDATE and POST_PHYSICS these are the step's: a frame with several
 * steps gives each press to one of them. In UPDATE and LATE_UPDATE they are
 * the frame's: a press in any of its steps counts, once, and a frame with no
 * step has none. */
typedef struct EngActionState {
    uint32_t struct_size;  /* set by the caller */
    EngBool held;          /* down now */
    EngBool pressed;       /* went down this step or frame */
    EngBool released;      /* went up this step or frame */
    float x, y;            /* an axis action's value; x alone for one axis, 0 for a button */
} EngActionState;
/* An action input.json does not name reads as up and at rest: a kit cannot
 * tell it from one nobody is pressing, as with the old table. */
ENG_API EngResult engGetActionState(EngWorld* world, const char* action, EngActionState* out);

/* The mouse's movement since the last call, in raw counts (apply your own
 * sensitivity). Drained on read: one reader. With
 * more than one, use engGetLookTotal. */
ENG_API EngResult engReadLookDelta(EngWorld* world, float* out_dx, float* out_dy);

/* All the mouse's movement so far, in raw counts. Any number of readers: keep
 * the last value and subtract. */
ENG_API EngResult engGetLookTotal(EngWorld* world, double* out_x, double* out_y);

/* Mouse-look capture: the cursor hidden and held. A no-op with no window. */
ENG_API EngResult engSetCursorCaptured(EngWorld* world, EngBool captured);
ENG_API EngBool engIsCursorCaptured(EngWorld* world);

ENG_EXTERN_C_END
#endif /* ENG_INPUT_H */
