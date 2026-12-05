/* hud.h: the sample game's HUD on libgui (WO-067).
 *
 * A health bar, a crosshair and a pause menu, built once a frame with
 * libgui's C API on the LibguiUi that engUiBeginFrame hands the game. Plain C,
 * no engine calls: the sample program shows it over a scene, and
 * tests/game_ui_test.cpp drives it with a keyboard, a mouse and a gamepad's
 * navigation.
 *
 * Escape (a gamepad's Back) opens the menu and closes it. In the menu, Tab or
 * the gamepad moves between Resume and Quit, Space, Enter or the gamepad's
 * accept presses one, and a click works as anywhere.
 *
 * The console is a screen in the world (a panel, engUiCreatePanel): the fuel
 * in a tank and a Vent button that empties it. The mouse reaches it through
 * the camera's ray. */
#ifndef HUD_H
#define HUD_H
#include <libgui.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct HudState {
    float health;      /* 0..100, drawn as the bar */
    int   paused;      /* the menu is up */
    int   quit;        /* Quit was pressed */
    /* What the last frame built, for a test to aim at. */
    LibguiRect resume_rect, quit_rect;
    int        resume_focused, quit_focused;
    int        crosshair_drawn;
} HudState;

typedef struct ConsoleState {
    float fuel;        /* 0..100 */
    int   vents;       /* times Vent was pressed */
} ConsoleState;

/* One frame of the HUD on ui, whose window is width x height logical units. */
void hud_frame(LibguiUi* ui, HudState* s, float width, float height);

/* One frame of the console, on a panel's ui. Vent empties the tank. */
void console_frame(LibguiUi* ui, ConsoleState* s);

#ifdef __cplusplus
}
#endif
#endif /* HUD_H */
