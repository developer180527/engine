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

/* ── Panels: UI on a surface in the world (a cockpit screen, a terminal) ──
 *
 * A panel is drawn into a texture, and engUiCreatePanel gives the material
 * that shows it: put it in the EngMeshRenderer.material_override of an entity
 * showing the built-in plane (ENG_PRIMITIVE_PLANE). The panel IS that plane:
 * the entity's local XZ square, -0.5 to 0.5, facing +Y, its top edge at -Z.
 * Scale the Transform to the panel's shape (x = width, z = height, in any
 * units). Turned +90 degrees about X (rotation x = 0.7071, w = 0.7071) it
 * faces +Z, top up: toward a camera looking along -Z. The material is lit
 * like any surface.
 *
 * Frames are built as for the screen, between engUiBeginPanelFrame and
 * engUiEndPanelFrame, and only when needed: the texture keeps the last frame.
 * A frame is drawn after the scene, so the scene shows it one engine frame
 * after it is built.
 *
 * The window's pointer reaches a panel through the primary camera's ray, from
 * its front, while the screen's UI does not want the pointer; a press on a
 * panel holds the pointer there until released. EngUiFrame.wants_pointer
 * counts a panel under the pointer. Keys and engUiPushNav stay with the
 * screen's UI. At most 4 panels at once. */
typedef uint32_t EngUiPanel;   /* 0: none. Never reused */

typedef struct EngUiPanelDesc {
    uint32_t struct_size;      /* ENG_INIT(EngUiPanelDesc) */
    float width, height;       /* in libgui's logical units, at least 1 */
    float scale;               /* texture pixels per unit; 0: 2. At most 4096 pixels a side */
    EngEntity entity;          /* the plane it is shown on, alive in this world */
} EngUiPanelDesc;

/* Makes a panel and its material. ENG_ERROR_REFUSED when the renderer draws
 * no more panels (or none: an offscreen device, or a renderer behind the
 * contract without CAP_SURFACE_TEXTURE); ENG_ERROR_INVALID_ARGUMENT
 * for a size or scale out of range or an entity not in this world;
 * ENG_ERROR_UNSUPPORTED as above. */
ENG_API EngResult engUiCreatePanel(EngWorld* world, const EngUiPanelDesc* desc,
                                   EngUiPanel* out_panel, uint32_t* out_material);
/* Frees the panel, its texture and its material: take the material off any
 * entity first, or it draws as a missing one. ENG_ERROR_NOT_FOUND for a panel
 * not made, or already destroyed. */
ENG_API EngResult engUiDestroyPanel(EngWorld* world, EngUiPanel panel);
/* As engUiBeginFrame, for a panel: out->width and height are the panel's,
 * out->scale its pixels per unit, out->wants_pointer whether the pointer is on
 * it. ENG_ERROR_NOT_FOUND for an unknown panel. */
ENG_API EngResult engUiBeginPanelFrame(EngWorld* world, EngUiPanel panel, EngUiFrame* out);
ENG_API EngResult engUiEndPanelFrame(EngWorld* world, EngUiPanel panel);
/* As engUiNeedsFrame, for a panel: none built yet, pointer input waiting for
 * it, or libgui asked to be woken. */
ENG_API EngResult engUiPanelNeedsFrame(EngWorld* world, EngUiPanel panel, EngBool* out_needed);

/* ── Images: a picture the UI draws (a title's backdrop, an icon) ──
 * Made from pixels the game decoded: the engine reads only cooked files, and
 * a picture is the game's own. The handle is libgui's texture index, for
 * libgui_painter_image (opaque), libgui_painter_image_alpha (straight alpha:
 * LIBGUI_IMAGE_STRAIGHT) and the rest, on the screen or a panel. Kept until
 * engUiDestroyImage or the world ends (engDestroyWorld), as panels are. */
typedef uint64_t EngUiImage;   /* 0: none */

typedef struct EngUiImageDesc {
    uint32_t struct_size;      /* ENG_INIT(EngUiImageDesc) */
    uint32_t width, height;    /* pixels, 1 to the GPU's largest texture */
    uint32_t row_bytes;        /* from one row's start to the next; 0: width * 4 */
    const void* pixels;        /* RGBA8, sRGB-encoded, straight alpha, rows top first; copied */
} EngUiImageDesc;

/* ENG_ERROR_INVALID_ARGUMENT for no pixels, a size out of range or rows
 * shorter than width * 4;
 * ENG_ERROR_REFUSED when the renderer draws no UI (an offscreen device) or
 * holds as many images as it allows (64); ENG_ERROR_UNSUPPORTED as above. */
ENG_API EngResult engUiCreateImage(EngWorld* world, const EngUiImageDesc* desc, EngUiImage* out_image);
/* A frame still drawing it draws nothing there. ENG_ERROR_NOT_FOUND for an
 * image not made, or already destroyed. */
ENG_API EngResult engUiDestroyImage(EngWorld* world, EngUiImage image);

ENG_EXTERN_C_END
#endif /* ENG_UI_H */
