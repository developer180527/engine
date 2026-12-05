/* UNSTABLE (0.x): see eng_base.h.
 *
 * eng_ui.h: a game's UI (HUD, menus), drawn over the game by the renderer
 * (WO-067, docs/contracts/game-ui.md).
 *
 * The widgets are libgui's: build a frame between engUiBeginFrame and
 * engUiEndFrame with libgui's own C API (libgui.h, third_party/libgui), on the
 * LibguiUi the frame hands you. The engine does what libgui leaves to its
 * host: the window's pointer, keys and text go in before each frame, the frame
 * is drawn over everything the game drew, and its cursor shape reaches the
 * window. The last frame built is shown until the next one, so a HUD that
 * did not change need not be built again: build when engUiNeedsFrame says
 * libgui must, or when the game's own numbers changed. To show no UI, build
 * an empty frame.
 *
 *     EngUiFrame f = ENG_INIT(EngUiFrame);
 *     if (engUiBeginFrame(world, &f) == ENG_OK) {
 *         if (libgui_button(f.ui, "Resume").clicked) paused = 0;
 *         engUiEndFrame(world);
 *     }
 *
 * One UI per engine, the size of its window, whichever world asks. Main
 * thread only: from a frame callback or a system, never from a job.
 *
 * Nothing: ENG_ERROR_UNSUPPORTED from engUiBeginFrame when this engine has
 * no window (headless, a server) or was built without game UI
 * (ENGINE_WITH_GAME_UI=OFF, or without Rust). A game handles it by showing
 * no UI. */
#ifndef ENG_UI_H
#define ENG_UI_H
#include "eng_base.h"

ENG_EXTERN_C_BEGIN

struct LibguiUi;   /* libgui.h's handle */

typedef struct EngUiFrame {
    uint32_t struct_size;           /* ENG_INIT(EngUiFrame) */
    uint32_t libgui_abi_version;    /* the linked libgui's; compare LIBGUI_ABI_VERSION */
    struct LibguiUi* ui;            /* build this frame on it; valid until engUiEndFrame */
    float width, height;            /* the window, in logical units (libgui's) */
    float scale;                    /* pixels per logical unit */
    EngBool wants_pointer;          /* last frame: the pointer was over the UI */
    EngBool wants_keyboard;         /* last frame: a UI field had the keys */
    EngBool drawn;                  /* the renderer draws it (false: built, not shown) */
} EngUiFrame;

/* Begins this engine frame's UI. ENG_ERROR_REFUSED when a frame is already
 * begun; ENG_ERROR_UNSUPPORTED as above; ENG_ERROR_WRONG_THREAD off the main
 * thread. On anything but ENG_OK, out->ui is NULL. */
ENG_API EngResult engUiBeginFrame(EngWorld* world, EngUiFrame* out);
/* Finishes it; the renderer draws it at the end of the engine frame. A frame
 * left open is ended there too, with a warning. ENG_ERROR_REFUSED with no
 * frame begun. */
ENG_API EngResult engUiEndFrame(EngWorld* world);

/* Whether a frame must be built for the UI to be right: none built yet, the
 * window's size or scale changed, input is waiting for the UI, or libgui asked
 * to be woken (an animation, a caret's blink). Not whether the game's own
 * numbers changed: a game builds when either says so. *out_needed is false
 * while a frame is open, and on any error. ENG_ERROR_UNSUPPORTED as above. */
ENG_API EngResult engUiNeedsFrame(EngWorld* world, EngBool* out_needed);

/* What a gamepad sends a menu, for a game that reads its own pad (the engine
 * has no gamepad input yet) or anything else with no keyboard. Takes effect at
 * the next engUiBeginFrame. NEXT and PREVIOUS move focus over every control,
 * ACCEPT presses the focused one, BACK is Escape. Send a press and then a
 * release, as a key. ENG_ERROR_INVALID_ARGUMENT for another value. */
typedef uint32_t EngUiNav;
enum {
    ENG_UI_NAV_NEXT = 0,
    ENG_UI_NAV_PREVIOUS = 1,
    ENG_UI_NAV_ACCEPT = 2,
    ENG_UI_NAV_BACK = 3
};
ENG_API EngResult engUiPushNav(EngWorld* world, EngUiNav nav, EngBool pressed);

ENG_EXTERN_C_END
#endif /* ENG_UI_H */
