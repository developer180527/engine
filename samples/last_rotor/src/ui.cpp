// ── ui.cpp — the title, the HUD, the pause menu and the game over ───────────
//
// Built each frame it must be with libgui's C API, on the UI the engine hands
// the game (eng_ui.h). Which screen is up decides the rest: the title and the
// pause menu pause the simulation (engSetSimulationPaused) and free the mouse;
// play captures it. A frame is built only when what it shows changed or
// libgui asks for one (engUiNeedsFrame), so a still HUD costs nothing.
//
// Keyboard and mouse: Escape pauses and resumes, Tab moves between buttons,
// Enter or Space presses one, a click works anywhere. A gamepad reaches the
// menus through engUiPushNav once the engine reads one (it does not yet).
#include "game.h"

#if LAST_ROTOR_UI
#include <libgui.h>

#include <cstdio>
#include <cstring>

namespace rotor {

namespace {

LibguiColor rgba(float r, float g, float b, float a) {
    LibguiColor c;
    c.r = r; c.g = g; c.b = b; c.a = a;
    return c;
}

LibguiFrame panelFrame(float alpha) {
    LibguiFrame f;
    std::memset(&f, 0, sizeof f);
    f.fill = rgba(0.03f, 0.035f, 0.045f, alpha);
    f.radius = 6.0f;
    return f;
}

LibguiLayout column(float pad, float gap, uint8_t alignCross = 0) {
    LibguiLayout l;
    std::memset(&l, 0, sizeof l);
    l.axis = 1;
    l.width.kind = LIBGUI_SIZE_GROW;  l.width.value = 1.0f;
    l.height.kind = LIBGUI_SIZE_GROW; l.height.value = 1.0f;
    l.pad_left = l.pad_right = l.pad_top = l.pad_bottom = pad;
    l.gap = gap;
    l.align_cross = alignCross;
    return l;
}

LibguiLayout fixedHeight(float h) {
    LibguiLayout l = column(0, 0);
    l.height.kind = LIBGUI_SIZE_FIXED;
    l.height.value = h;
    return l;
}

// Text drawn at a size the widgets do not have: the title and the ammo count.
struct BigText { char text[64]; float size; LibguiColor color; uint32_t align; };   // 0 left, 1 centre, 2 right
void paintBigText(LibguiPainter* p, LibguiRect r, void* user) {
    const BigText* t = static_cast<const BigText*>(user);
    if (t->align == 1) libgui_painter_text_centered(p, r, t->size, t->color, t->text);
    else if (t->align == 2) libgui_painter_text_right(p, r, t->size, t->color, t->text);
    else libgui_painter_text_left(p, r, t->size, t->color, t->text);
}
void dropBigText(void* user) { delete static_cast<BigText*>(user); }
// libgui paints when the frame ends, after the builder has returned: the
// painter is given its own copy, freed by libgui when the frame is over.
void bigText(LibguiUi* ui, const char* id, const char* text, float size, LibguiColor color, uint32_t align) {
    BigText* t = new BigText{{}, size, color, align};
    std::snprintf(t->text, sizeof t->text, "%s", text);
    LibguiPaintFn paint;
    paint.paint = paintBigText;
    paint.drop_user = dropBigText;
    paint.user = t;
    libgui_add_leaf(ui, libgui_id_from_name(id), fixedHeight(size * 1.25f), 0, paint);
}

void paintCrosshair(LibguiPainter* p, LibguiRect r, void*) {
    const float cx = r.x + r.w * 0.5f, cy = r.y + r.h * 0.5f;
    const float gap = 4.0f, len = 7.0f, w = 2.0f;
    const LibguiColor c = rgba(0.95f, 0.95f, 0.9f, 0.85f);
    libgui_painter_line(p, cx - gap - len, cy, cx - gap, cy, w, c);
    libgui_painter_line(p, cx + gap, cy, cx + gap + len, cy, w, c);
    libgui_painter_line(p, cx, cy - gap - len, cx, cy - gap, w, c);
    libgui_painter_line(p, cx, cy + gap, cx, cy + gap + len, w, c);
}

LibguiRect rect(float x, float y, float w, float h) {
    LibguiRect r;
    r.x = x; r.y = y; r.w = w; r.h = h;
    return r;
}

// ── The HUD ─────────────────────────────────────────────────────────────────
void hud(LibguiUi* ui, const Game& g, float width, float height) {
    const Player& p = g.player;
    char text[96];

    // The objective, top left.
    libgui_open_layer(ui, libgui_id_from_name("hud.objective"), 1, rect(16, 16, 360, 64), panelFrame(0.6f));
    libgui_open_container(ui, libgui_id_from_name("hud.objective.col"), column(10, 4), LibguiFrame{});
    libgui_label(ui, "Survive the square. Find the way out.");
    std::snprintf(text, sizeof text, "Killed %d", p.kills);
    libgui_label_muted(ui, text);
    libgui_close_container(ui);
    libgui_close_layer(ui);

    // Health, bottom left.
    const float health = p.health < 0 ? 0 : p.health > tune::kPlayerHealth ? tune::kPlayerHealth : p.health;
    libgui_open_layer(ui, libgui_id_from_name("hud.health"), 1, rect(16, height - 80, 260, 64), panelFrame(0.6f));
    libgui_open_container(ui, libgui_id_from_name("hud.health.col"), column(10, 6), LibguiFrame{});
    std::snprintf(text, sizeof text, "Health %d", (int)(health + 0.5f));
    libgui_label(ui, text);
    libgui_progress(ui, "", health / tune::kPlayerHealth);
    libgui_close_container(ui);
    libgui_close_layer(ui);

    // Ammunition, bottom right: the magazine large, the reserve beside it.
    libgui_open_layer(ui, libgui_id_from_name("hud.ammo"), 1, rect(width - 216, height - 96, 200, 80), panelFrame(0.6f));
    libgui_open_container(ui, libgui_id_from_name("hud.ammo.col"), column(10, 2), LibguiFrame{});
    char ammo[32];
    std::snprintf(ammo, sizeof ammo, "%d / %d", p.magazine, p.reserve);
    bigText(ui, "hud.ammo.count", ammo, 30, p.magazine == 0 ? rgba(0.95f, 0.35f, 0.3f, 1) : rgba(0.95f, 0.95f, 0.9f, 1), 2);
    libgui_label_muted(ui, p.reloadLeft > 0 ? "Reloading" : p.magazine == 0 ? "R to reload" : "Pistol");
    libgui_close_container(ui);
    libgui_close_layer(ui);

    // The crosshair, in the middle.
    LibguiFrame none;
    std::memset(&none, 0, sizeof none);
    libgui_open_layer(ui, libgui_id_from_name("hud.crosshair"), 1, rect(width * 0.5f - 16, height * 0.5f - 16, 32, 32), none);
    LibguiPaintFn cross;
    cross.paint = paintCrosshair;
    cross.drop_user = nullptr;
    cross.user = nullptr;
    libgui_add_leaf(ui, libgui_id_from_name("hud.crosshair.leaf"), column(0, 0), 0, cross);
    libgui_close_layer(ui);
}

// ── A menu: a titled column of buttons in the middle of the window ──────────
void openMenu(LibguiUi* ui, const char* id, float width, float height, float w, float h, float alpha) {
    libgui_open_layer(ui, libgui_id_from_name(id), 2, rect((width - w) * 0.5f, (height - h) * 0.5f, w, h), panelFrame(alpha));
    libgui_open_container(ui, libgui_id_from_name(id) ^ 1, column(24, 10, 1), LibguiFrame{});
}
void closeMenu(LibguiUi* ui) {
    libgui_close_container(ui);
    libgui_close_layer(ui);
}

void title(LibguiUi* ui, Game& g, float width, float height) {
    // The square behind, darkened.
    libgui_open_layer(ui, libgui_id_from_name("title.shade"), 1, rect(0, 0, width, height), panelFrame(0.55f));
    libgui_close_layer(ui);
    openMenu(ui, "title.menu", width, height, 420, 320, 0.0f);
    bigText(ui, "title.name", "THE LAST ROTOR", 44, rgba(0.92f, 0.86f, 0.72f, 1), 1);
    libgui_label_muted(ui, "Get out of the town. Reach the base. Catch the last helicopter.");
    libgui_space(ui, 18);
    if (libgui_button_primary(ui, "Play").clicked) g.ui.screen = Screen::Playing, g.restart = true;
    if (libgui_button(ui, "Quit").clicked) g.ui.quit = true;
    closeMenu(ui);
}

void pauseMenu(LibguiUi* ui, Game& g, bool justOpened) {
    LibguiModalOptions opts;
    libgui_modal_options_default(&opts);
    opts.width = 300;
    libgui_open_modal(ui, "pause", "Paused", &opts);
    const bool resume = libgui_button_primary(ui, "Resume").clicked;
    const bool toTitle = libgui_button(ui, "Quit to title").clicked;
    const bool quit = libgui_button(ui, "Quit game").clicked;
    const LibguiModalResponse m = libgui_close_modal(ui);
    // Escape closes it too, but not the press that opened it this frame.
    if (resume || (m.cancelled && !justOpened)) g.ui.screen = Screen::Playing;
    if (toTitle) g.ui.screen = Screen::Title;
    if (quit) g.ui.quit = true;
}

void gameOver(LibguiUi* ui, Game& g) {
    LibguiModalOptions opts;
    libgui_modal_options_default(&opts);
    opts.width = 320;
    libgui_open_modal(ui, "dead", "You died", &opts);
    char text[64];
    std::snprintf(text, sizeof text, "%d killed before they got you.", g.player.kills);
    libgui_label(ui, text);
    libgui_space(ui, 8);
    if (libgui_button_primary(ui, "Try again").clicked) g.restart = true;
    if (libgui_button(ui, "Quit to title").clicked) g.ui.screen = Screen::Title;
    libgui_close_modal(ui);
}

// What the HUD shows, to build only when it changes.
uint64_t hudKey(const Game& g, float width, float height) {
    const Player& p = g.player;
    uint64_t k = (uint64_t)g.ui.screen;
    auto mix = [&k](uint64_t v) { k = (k ^ v) * 1099511628211ull; };
    mix((uint64_t)(p.health + 0.5f));
    mix((uint64_t)p.magazine);
    mix((uint64_t)p.reserve);
    mix(p.reloadLeft > 0);
    mix((uint64_t)p.kills);
    mix(p.dead);
    mix((uint64_t)width);
    mix((uint64_t)height);
    return k;
}

}  // namespace

void uiFrame(Game& g) {
    EngWorld* w = g.world.get();
    UiState& u = g.ui;
    if (!u.available) return;

    // The player died: the game-over screen. Alive again (Try again, or Space
    // in the simulation): back to play.
    if (u.screen == Screen::Playing && g.player.dead) u.screen = Screen::Dead;
    if (u.screen == Screen::Dead && !g.player.dead && !g.restart) u.screen = Screen::Playing;

    EngBool needed = ENG_FALSE;
    if (engUiNeedsFrame(w, &needed) != ENG_OK) {
        u.available = false;   // no window, or no game UI in this build: none shown
        return;
    }
    EngUiFrame f = ENG_INIT(EngUiFrame);
    // Built when libgui asks, or the game's numbers changed.
    if (!needed && hudKey(g, u.width, u.height) == u.lastKey) return;
    if (engUiBeginFrame(w, &f) != ENG_OK) {
        u.available = false;
        return;
    }
    u.width = f.width;
    u.height = f.height;
    const Screen before = u.screen;
    bool justPaused = false;
    if (u.screen == Screen::Playing && libgui_key_pressed(f.ui, LIBGUI_KEY_ESCAPE)) {
        u.screen = Screen::Paused;
        justPaused = true;
    }
    switch (u.screen) {
    case Screen::Title: title(f.ui, g, f.width, f.height); break;
    case Screen::Playing: hud(f.ui, g, f.width, f.height); break;
    case Screen::Paused:
        hud(f.ui, g, f.width, f.height);
        pauseMenu(f.ui, g, justPaused);
        break;
    case Screen::Dead:
        hud(f.ui, g, f.width, f.height);
        gameOver(f.ui, g);
        break;
    }
    engUiEndFrame(w);
    u.lastKey = u.screen == before ? hudKey(g, f.width, f.height) : 0;   // a new screen: build it next frame too
}

}  // namespace rotor

#else   // a build without game UI: no screens, and the window's title is the HUD (main.cpp)

namespace rotor {
void uiFrame(Game&) {}
}  // namespace rotor

#endif
