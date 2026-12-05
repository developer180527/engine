/* eng_ui_test: a game's UI through the C API, eng_ui.h (WO-067).
 *
 *   1. nothing: a headless engine has no UI, by name, and ui stays NULL;
 *      bad arguments are refused
 *   2. a hidden window: the UI is made and drawn by the real renderer; a
 *      second begin and an end with none begun are refused; frames are built
 *      and presented through engStep, the sample HUD on them
 *   3. a gamepad's navigation through engUiPushNav reaches the HUD's menu:
 *      Back opens it, Next and Accept press Quit
 *   4. idle: once built, a still HUD needs no frame, and engine frames with
 *      none built show the last one again (on the real renderer); a gamepad's
 *      move asks for one
 *
 * Part 2 and 3 need a display: without one the test stops after part 1 and
 * exits 77 (skipped), like eng_window_test. */
#include <eng/engine.h>
#include <libgui.h>

#include "../samples/hud_game/hud.h"

#include <stdio.h>
#include <string.h>

static int failures = 0;
#define CHECK(c, ...) do { if (c) { printf("  ok    "); printf(__VA_ARGS__); printf("\n"); } \
    else { printf("  FAIL  "); printf(__VA_ARGS__); printf("\n"); ++failures; } } while (0)

static EngEngine* make_engine(void) {
    EngEngineDesc d = ENG_INIT(EngEngineDesc);
    d.api_version = ENG_API_VERSION;
    d.app_name = "eng_ui_test";
    d.pacing = ENG_PACING_HOST;
    EngEngine* e = NULL;
    if (engCreateEngine(&d, &e) != ENG_OK) {
        printf("  FAIL  engCreateEngine: %s\n", engGetLastErrorMessage());
        return NULL;
    }
    return e;
}

/* One engine frame with the HUD built on it. */
static EngResult hud_step(EngEngine* e, EngWorld* w, HudState* hud) {
    EngUiFrame f = ENG_INIT(EngUiFrame);
    EngResult r = engUiBeginFrame(w, &f);
    if (r != ENG_OK) return r;
    hud_frame(f.ui, hud, f.width, f.height);
    r = engUiEndFrame(w);
    engPumpEvents(e);
    engStep(e, NULL);
    return r;
}

static void nav(EngEngine* e, EngWorld* w, HudState* hud, EngUiNav n) {
    engUiPushNav(w, n, ENG_TRUE);
    hud_step(e, w, hud);
    engUiPushNav(w, n, ENG_FALSE);
    hud_step(e, w, hud);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("eng_ui_test\n");

    /* 1. Nothing */
    {
        EngEngine* e = make_engine();
        if (!e) return 1;
        EngWorld* w = NULL;
        CHECK(engCreateWorld(e, NULL, &w) == ENG_OK, "a world, no window: the engine is headless");
        EngUiFrame f = ENG_INIT(EngUiFrame);
        f.ui = (struct LibguiUi*)&f;   /* garbage: the call must clear it */
        EngResult r = engUiBeginFrame(w, &f);
        CHECK(r == ENG_ERROR_UNSUPPORTED && f.ui == NULL, "headless: no UI, by name (%s), and ui is NULL",
              engGetLastErrorMessage());
        CHECK(engUiEndFrame(w) == ENG_ERROR_UNSUPPORTED, "and no frame to end");
        CHECK(engUiPushNav(w, ENG_UI_NAV_ACCEPT, ENG_TRUE) == ENG_ERROR_UNSUPPORTED, "and no menu to steer");
        EngBool needed = ENG_TRUE;
        CHECK(engUiNeedsFrame(w, &needed) == ENG_ERROR_UNSUPPORTED && needed == ENG_FALSE,
              "and no frame needed");
        CHECK(engUiNeedsFrame(w, NULL) == ENG_ERROR_INVALID_ARGUMENT, "a NULL out_needed is refused");
        CHECK(engUiPushNav(w, 9, ENG_TRUE) == ENG_ERROR_INVALID_ARGUMENT, "a nav that is not one is refused by name: %s",
              engGetLastErrorMessage());
        CHECK(engUiBeginFrame(w, NULL) == ENG_ERROR_INVALID_ARGUMENT, "NULL out is refused");
        EngUiFrame unset;
        memset(&unset, 0, sizeof unset);
        CHECK(engUiBeginFrame(w, &unset) == ENG_ERROR_INVALID_ARGUMENT, "an unset struct_size is refused");
        CHECK(engUiBeginFrame(NULL, &f) != ENG_OK, "a NULL world is refused");
        engDestroyWorld(w);
        engDestroyEngine(e);
    }

    /* 2. A hidden window */
    EngEngine* e = make_engine();
    if (!e) return 1;
    EngWindowCapabilities caps = ENG_INIT(EngWindowCapabilities);
    engGetWindowCapabilities(e, &caps);
    if (!caps.max_windows) {
        engDestroyEngine(e);
        if (failures) return 1;
        printf("SKIP no display: the window parts need one\n");
        return 77;
    }
    EngWindowDesc wd = ENG_INIT(EngWindowDesc);
    wd.title = "eng_ui_test";
    wd.flags = ENG_WINDOW_HIDDEN;
    wd.width = 800; wd.height = 500;
    EngWindow win = 0;
    if (engCreateWindow(e, &wd, &win) != ENG_OK) {
        printf("  FAIL  engCreateWindow: %s\n", engGetLastErrorMessage());
        engDestroyEngine(e);
        return 1;
    }
    EngWorld* w = NULL;
    CHECK(engCreateWorld(e, NULL, &w) == ENG_OK, "a world in a windowed engine");

    EngUiFrame f = ENG_INIT(EngUiFrame);
    EngResult r = engUiBeginFrame(w, &f);
    CHECK(r == ENG_OK && f.ui != NULL, "a UI frame begins (%s)", r ? engGetLastErrorMessage() : "ok");
    CHECK(f.libgui_abi_version == LIBGUI_ABI_VERSION, "the engine's libgui is the one this program was built for (%u)",
          f.libgui_abi_version);
    CHECK(f.drawn == ENG_TRUE, "the renderer draws it");
    CHECK(f.width == 800.0f && f.height == 500.0f && f.scale >= 1.0f, "the window's size: %gx%g at %gx",
          f.width, f.height, f.scale);
    EngUiFrame again = ENG_INIT(EngUiFrame);
    CHECK(engUiBeginFrame(w, &again) == ENG_ERROR_REFUSED && again.ui == NULL, "a second begin is refused: %s",
          engGetLastErrorMessage());
    if (f.ui) libgui_label(f.ui, "hello");
    CHECK(engUiEndFrame(w) == ENG_OK, "the frame ends");
    CHECK(engUiEndFrame(w) == ENG_ERROR_REFUSED, "a second end is refused: %s", engGetLastErrorMessage());
    CHECK(engStep(e, NULL) == ENG_OK, "and the engine frame draws it");

    HudState hud;
    memset(&hud, 0, sizeof hud);
    hud.health = 60.0f;
    int ok = 1;
    for (int i = 0; i < 30; ++i) ok &= hud_step(e, w, &hud) == ENG_OK;
    CHECK(ok && hud.crosshair_drawn && !hud.paused, "30 frames of the sample HUD, drawn by the renderer");

    /* 3. A gamepad */
    nav(e, w, &hud, ENG_UI_NAV_BACK);
    hud_step(e, w, &hud);
    CHECK(hud.paused, "Back opens the menu");
    nav(e, w, &hud, ENG_UI_NAV_NEXT);
    nav(e, w, &hud, ENG_UI_NAV_ACCEPT);
    hud_step(e, w, &hud);
    CHECK(hud.quit == 1, "Next and Accept press Quit");

    /* 4. Idle */
    {
        HudState still;
        memset(&still, 0, sizeof still);
        still.health = 40.0f;
        EngBool needed = ENG_FALSE;
        int built = 0, i;
        for (i = 0; i < 60; ++i) {   /* as a game would: build only when needed */
            engUiNeedsFrame(w, &needed);
            if (needed || i == 0) { hud_step(e, w, &still); ++built; }
            else { engPumpEvents(e); engStep(e, NULL); }
        }
        engUiNeedsFrame(w, &needed);
        CHECK(!needed, "a still HUD needs no frame once built (%d built in 60)", built);
        ok = 1;
        for (i = 0; i < 30; ++i) { engPumpEvents(e); ok &= engStep(e, NULL) == ENG_OK; }
        CHECK(ok, "30 engine frames with none built: the last one is drawn again");
        engUiPushNav(w, ENG_UI_NAV_NEXT, ENG_TRUE);
        engUiNeedsFrame(w, &needed);
        CHECK(needed, "a gamepad's move asks for a frame");
        hud_step(e, w, &still);
        engUiPushNav(w, ENG_UI_NAV_NEXT, ENG_FALSE);
        hud_step(e, w, &still);
    }

    /* A frame left open ends with the engine frame, and the next begins. */
    EngUiFrame open = ENG_INIT(EngUiFrame);
    engUiBeginFrame(w, &open);
    engStep(e, NULL);
    EngUiFrame next = ENG_INIT(EngUiFrame);
    CHECK(engUiBeginFrame(w, &next) == ENG_OK, "a frame left open was ended by the engine frame");
    engUiEndFrame(w);

    engDestroyWorld(w);
    CHECK(engDestroyEngine(e) == ENG_OK, "the engine ends with its UI");
    if (failures) { printf("\neng_ui_test: %d FAILURE(S)\n", failures); return 1; }
    printf("\neng_ui_test: ALL PASS\n");
    return 0;
}
