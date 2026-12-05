/* hud_game: a game's HUD on libgui, through the C API (WO-067).
 *
 *   build/sample_hud
 *
 * A ring of cubes under a camera, and over it a health bar that drains and
 * refills, a crosshair, and a pause menu. Escape opens the menu and closes
 * it; Tab moves between its buttons and Space or Enter presses one; the mouse
 * works as anywhere. Quit ends the program.
 *
 * The HUD itself is hud.c: libgui's own C API on the LibguiUi that
 * engUiBeginFrame hands over. What this file adds is the engine around it,
 * and the rule that keeps a still HUD free: the last frame built stays on
 * screen, so it is built again only when engUiNeedsFrame says libgui must
 * (input, an animation, a resize) or a number it shows changed. The health
 * bar moves in whole points, so the HUD is built a few times a second, not
 * every frame; paused, not at all. */
#include <eng/engine.h>

#include "hud.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

typedef struct Game {
    EngWorld* world;
    HudState hud;
    int ui_missing;    /* engUiBeginFrame said UNSUPPORTED: said so once */
    int shown_health;  /* what the last frame built shows; -1: none built */
    int shown_paused;
    unsigned long long frames, built;
} Game;

static EngEntity spawn(EngWorld* w, const char* name, EngTransform t) {
    EngEntity e = 0;
    engCreateEntity(w, name, &e);
    engAddComponent(w, e, engFindComponent(w, "core.Transform"), &t, sizeof t);
    return e;
}

static EngTransform pose(float x, float y, float z, float pitch) {
    EngTransform t;
    memset(&t, 0, sizeof t);
    t.position.x = x; t.position.y = y; t.position.z = z;
    t.rotation.x = sinf(pitch * 0.5f); t.rotation.w = cosf(pitch * 0.5f);
    t.scale.x = t.scale.y = t.scale.z = 1.0f;
    return t;
}

static void build_scene(EngWorld* w) {
    EngEntity cam = spawn(w, "MainCamera", pose(0.0f, 4.0f, 12.0f, -0.3f));
    engAddComponent(w, cam, engFindComponent(w, "core.Camera"), NULL, 0);   /* the defaults: primary */
    EngEntity sun = spawn(w, "Sun", pose(0.0f, 0.0f, 0.0f, -0.9f));
    engAddComponent(w, sun, engFindComponent(w, "core.Light"), NULL, 0);
    uint32_t cube = 0;
    if (engGetPrimitiveMesh(w, ENG_PRIMITIVE_CUBE, &cube) != ENG_OK) return;
    const EngComponent renderer = engFindComponent(w, "core.MeshRenderer");
    for (int i = 0; i < 8; ++i) {
        const float a = (float)i * 0.785398f;
        EngEntity e = spawn(w, NULL, pose(cosf(a) * 5.0f, 0.0f, sinf(a) * 5.0f, 0.0f));
        EngMeshRenderer mr;
        memset(&mr, 0, sizeof mr);
        mr.mesh = cube;
        engAddComponent(w, e, renderer, &mr, sizeof mr);
    }
}

static void frame(void* user, EngEngine* engine) {
    Game* g = (Game*)user;
    EngTime t = ENG_INIT(EngTime);
    const float dt = engGetTime(g->world, &t) == ENG_OK ? t.delta_seconds : 1.0f / 60.0f;
    if (!g->hud.paused) {   /* the game "plays": health drains, and refills at zero */
        g->hud.health -= 8.0f * dt;
        if (g->hud.health <= 0.0f) g->hud.health = 100.0f;
    }

    /* Build only when something on it would change. */
    ++g->frames;
    const int health = (int)(g->hud.health + 0.5f);
    EngBool needed = ENG_FALSE;
    const EngResult nr = engUiNeedsFrame(g->world, &needed);
    if (nr == ENG_OK && !needed && health == g->shown_health && g->hud.paused == g->shown_paused) return;

    EngUiFrame f = ENG_INIT(EngUiFrame);
    const EngResult r = engUiBeginFrame(g->world, &f);
    if (r != ENG_OK) {
        if (!g->ui_missing) printf("no UI: %s\n", engGetLastErrorMessage());
        g->ui_missing = 1;
        return;
    }
    if (f.libgui_abi_version != LIBGUI_ABI_VERSION) {   /* built against another libgui */
        printf("libgui ABI %u, this program was built for %u: no UI\n", f.libgui_abi_version, LIBGUI_ABI_VERSION);
        engUiEndFrame(g->world);
        engRequestQuit(engine);
        return;
    }
    hud_frame(f.ui, &g->hud, f.width, f.height);
    engUiEndFrame(g->world);
    g->shown_health = health;
    g->shown_paused = g->hud.paused;
    ++g->built;
    if (g->hud.quit) engRequestQuit(engine);
}

int main(void) {
    EngEngineDesc d = ENG_INIT(EngEngineDesc);
    d.api_version = ENG_API_VERSION;
    d.app_name = "hud_game";
    EngEngine* engine = NULL;
    if (engCreateEngine(&d, &engine) != ENG_OK) { printf("%s\n", engGetLastErrorMessage()); return 1; }

    EngWindowDesc wd = ENG_INIT(EngWindowDesc);
    wd.title = "hud_game: Escape for the menu";
    wd.width = 1280; wd.height = 720;
    EngWindow window = 0;
    if (engCreateWindow(engine, &wd, &window) != ENG_OK) {
        printf("no window: %s\n", engGetLastErrorMessage());
        engDestroyEngine(engine);
        return 1;
    }

    Game g;
    memset(&g, 0, sizeof g);
    g.hud.health = 100.0f;
    g.shown_health = -1;
    if (engCreateWorld(engine, NULL, &g.world) != ENG_OK) {
        printf("%s\n", engGetLastErrorMessage());
        engDestroyEngine(engine);
        return 1;
    }
    build_scene(g.world);

    const EngResult r = engRun(engine, frame, &g);
    printf("hud_game: the HUD was built in %llu of %llu frames\n", g.built, g.frames);
    engDestroyWorld(g.world);
    engDestroyEngine(engine);
    return r == ENG_OK ? 0 : 1;
}
