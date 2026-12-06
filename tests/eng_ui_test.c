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
 *   5. panels: a panel on a plane in the scene, drawn by the real renderer
 *      into its texture through the material it gives; refusals by name; a
 *      fifth panel is refused (WO-067 step 3b)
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
        EngUiPanelDesc pd = ENG_INIT(EngUiPanelDesc);
        pd.width = 100; pd.height = 50;
        engCreateEntity(w, NULL, &pd.entity);
        EngUiPanel panel = 9;
        uint32_t material = 9;
        CHECK(engUiCreatePanel(w, &pd, &panel, &material) == ENG_ERROR_UNSUPPORTED && panel == 0 && material == 0,
              "and no panel: %s", engGetLastErrorMessage());
        {   /* an image: the same answer, and its arguments checked first */
            static const unsigned char px[4 * 4] = {255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255};
            EngUiImageDesc id = ENG_INIT(EngUiImageDesc);
            id.width = 2; id.height = 2; id.pixels = px;
            EngUiImage image = 9;
            CHECK(engUiCreateImage(w, &id, &image) == ENG_ERROR_UNSUPPORTED && image == 0, "and no image: %s",
                  engGetLastErrorMessage());
            id.pixels = NULL;
            CHECK(engUiCreateImage(w, &id, &image) == ENG_ERROR_INVALID_ARGUMENT, "an image with no pixels is refused");
            EngUiImageDesc unsetImage;
            memset(&unsetImage, 0, sizeof unsetImage);
            CHECK(engUiCreateImage(w, &unsetImage, &image) == ENG_ERROR_INVALID_ARGUMENT, "an unset struct_size is refused");
            CHECK(engUiDestroyImage(w, 5) == ENG_ERROR_UNSUPPORTED, "and none to destroy");
        }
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

    /* 5. Panels */
    {
        EngComponent transform = engFindComponent(w, "core.Transform");
        EngComponent renderer = engFindComponent(w, "core.MeshRenderer");
        EngEntity cam = 0, screen = 0;
        EngTransform t;
        memset(&t, 0, sizeof t);
        t.rotation.w = 1; t.scale.x = t.scale.y = t.scale.z = 1;
        engCreateEntity(w, "Camera", &cam);
        engAddComponent(w, cam, transform, &t, sizeof t);
        engAddComponent(w, cam, engFindComponent(w, "core.Camera"), NULL, 0);
        /* A 4 x 2 screen 5 ahead, its face turned to the camera, top up: +90 degrees about X. */
        t.position.z = -5; t.rotation.x = 0.7071068f; t.rotation.w = 0.7071068f;
        t.scale.x = 4; t.scale.z = 2;
        engCreateEntity(w, "Screen", &screen);
        engAddComponent(w, screen, transform, &t, sizeof t);

        EngUiPanelDesc pd = ENG_INIT(EngUiPanelDesc);
        pd.width = 200; pd.height = 100; pd.entity = screen;
        EngUiPanel panel = 0;
        uint32_t material = 0;
        EngResult r = engUiCreatePanel(w, &pd, &panel, &material);
        CHECK(r == ENG_OK && panel && material, "a panel on the screen entity, with a material (%s)",
              r ? engGetLastErrorMessage() : "ok");
        EngMeshRenderer mr;
        memset(&mr, 0, sizeof mr);
        CHECK(engGetPrimitiveMesh(w, ENG_PRIMITIVE_PLANE, &mr.mesh) == ENG_OK, "the built-in plane");
        mr.material_override = material;
        engAddComponent(w, screen, renderer, &mr, sizeof mr);

        EngBool needed = ENG_FALSE;
        CHECK(engUiPanelNeedsFrame(w, panel, &needed) == ENG_OK && needed, "it needs its first frame");
        EngUiFrame f = ENG_INIT(EngUiFrame);
        r = engUiBeginPanelFrame(w, panel, &f);
        CHECK(r == ENG_OK && f.ui && f.drawn && f.width == 200.0f && f.height == 100.0f && f.scale == 2.0f,
              "a panel frame begins: %gx%g at %gx, drawn", f.width, f.height, f.scale);
        EngUiFrame again = ENG_INIT(EngUiFrame);
        CHECK(engUiBeginPanelFrame(w, panel, &again) == ENG_ERROR_REFUSED && again.ui == NULL,
              "a second begin is refused: %s", engGetLastErrorMessage());
        CHECK(engUiDestroyPanel(w, panel) == ENG_ERROR_REFUSED, "and so is destroying it mid-frame");
        ConsoleState console;
        memset(&console, 0, sizeof console);
        console.fuel = 42.0f;
        if (f.ui) console_frame(f.ui, &console);   /* the sample's console */
        CHECK(engUiEndPanelFrame(w, panel) == ENG_OK, "the frame ends");
        CHECK(engUiEndPanelFrame(w, panel) == ENG_ERROR_REFUSED, "a second end is refused");
        int i;
        ok = 1;
        for (i = 0; i < 20; ++i) { engPumpEvents(e); ok &= engStep(e, NULL) == ENG_OK; }
        CHECK(ok, "20 engine frames draw the scene with the panel's texture on the plane");
        engUiPanelNeedsFrame(w, panel, &needed);
        CHECK(!needed, "a still panel needs no frame");

        EngUiPanelDesc bad = pd;
        bad.width = 0;
        EngUiPanel p2 = 0;
        uint32_t m2 = 0;
        CHECK(engUiCreatePanel(w, &bad, &p2, &m2) == ENG_ERROR_INVALID_ARGUMENT, "a panel of no width: %s",
              engGetLastErrorMessage());
        bad = pd;
        bad.entity = 0xFFFFFFFFull;
        CHECK(engUiCreatePanel(w, &bad, &p2, &m2) != ENG_OK && p2 == 0, "an entity not in this world: %s",
              engGetLastErrorMessage());
        CHECK(engUiBeginPanelFrame(w, 999, &f) == ENG_ERROR_NOT_FOUND, "an unknown panel: %s", engGetLastErrorMessage());

        EngUiPanel more[4] = {0, 0, 0, 0};
        int made = 0;
        for (i = 0; i < 4; ++i) if (engUiCreatePanel(w, &pd, &more[i], &m2) == ENG_OK) ++made;
        CHECK(made == 3, "three more make four");
        CHECK(engUiCreatePanel(w, &pd, &p2, &m2) == ENG_ERROR_REFUSED && p2 == 0, "a fifth is refused: %s",
              engGetLastErrorMessage());
        for (i = 0; i < 4; ++i) if (more[i]) engUiDestroyPanel(w, more[i]);

        {   /* A panel's material is the engine's: a game cannot unload it, or the
             * slot goes to the game's next material and destroying the panel
             * frees that instead. */
            EngUiPanel p3 = 0;
            uint32_t m3 = 0, mine = 0;
            EngMaterialDesc md = ENG_INIT(EngMaterialDesc);
            md.base_color.x = 0.5f; md.roughness = 0.5f;
            CHECK(engUiCreatePanel(w, &pd, &p3, &m3) == ENG_OK, "a panel to try");
            CHECK(engUnloadMaterial(w, m3) == ENG_ERROR_REFUSED, "its material cannot be unloaded: %s",
                  engGetLastErrorMessage());
            CHECK(engCreateMaterial(w, &md, &mine) == ENG_OK && mine != m3, "a material of the game's own");
            engUiDestroyPanel(w, p3);
            CHECK(engUnloadMaterial(w, mine) == ENG_OK, "destroying the panel left the game's material alone");
        }

        mr.material_override = 0;
        engSetComponent(w, screen, renderer, &mr, sizeof mr);
        CHECK(engUiDestroyPanel(w, panel) == ENG_OK, "the panel is destroyed");
        CHECK(engUiDestroyPanel(w, panel) == ENG_ERROR_NOT_FOUND, "once");
        engPumpEvents(e);
        CHECK(engStep(e, NULL) == ENG_OK, "and the scene draws on without it");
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
