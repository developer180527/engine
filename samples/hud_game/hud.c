/* hud.c: see hud.h. */
#include "hud.h"

#include <stdio.h>
#include <string.h>

static LibguiColor rgba(float r, float g, float b, float a) {
    LibguiColor c;
    c.r = r; c.g = g; c.b = b; c.a = a;
    return c;
}

static LibguiFrame panel(void) {
    LibguiFrame f;
    memset(&f, 0, sizeof f);
    f.fill = rgba(0.05f, 0.06f, 0.08f, 0.72f);
    f.radius = 6.0f;
    return f;
}

static LibguiLayout column(float pad, float gap) {
    LibguiLayout l;
    memset(&l, 0, sizeof l);
    l.axis = 1;
    l.width.kind = LIBGUI_SIZE_GROW;  l.width.value = 1.0f;
    l.height.kind = LIBGUI_SIZE_GROW; l.height.value = 1.0f;
    l.pad_left = l.pad_right = l.pad_top = l.pad_bottom = pad;
    l.gap = gap;
    return l;
}

/* The crosshair: four strokes around the centre of its rect, with a gap. */
static void paint_crosshair(LibguiPainter* p, LibguiRect r, void* user) {
    const float cx = r.x + r.w * 0.5f, cy = r.y + r.h * 0.5f;
    const float gap = 4.0f, len = 8.0f, w = 2.0f;
    const LibguiColor c = rgba(1.0f, 1.0f, 1.0f, 0.9f);
    libgui_painter_line(p, cx - gap - len, cy, cx - gap, cy, w, c);
    libgui_painter_line(p, cx + gap, cy, cx + gap + len, cy, w, c);
    libgui_painter_line(p, cx, cy - gap - len, cx, cy - gap, w, c);
    libgui_painter_line(p, cx, cy + gap, cx, cy + gap + len, w, c);
    *(int*)user = 1;
}

static void health_bar(LibguiUi* ui, const HudState* s) {
    LibguiRect r;
    r.x = 16.0f; r.y = 16.0f; r.w = 240.0f; r.h = 64.0f;
    libgui_open_layer(ui, libgui_id_from_name("hud.health"), 1, r, panel());
    libgui_open_container(ui, libgui_id_from_name("hud.health.col"), column(10.0f, 6.0f), (LibguiFrame){0});
    char text[32];
    const float h = s->health < 0.0f ? 0.0f : s->health > 100.0f ? 100.0f : s->health;
    snprintf(text, sizeof text, "Health %d", (int)(h + 0.5f));
    libgui_label(ui, text);
    libgui_progress(ui, "", h / 100.0f);
    libgui_close_container(ui);
    libgui_close_layer(ui);
}

static void crosshair(LibguiUi* ui, HudState* s, float width, float height) {
    const float size = 32.0f;
    LibguiRect r;
    r.x = width * 0.5f - size * 0.5f; r.y = height * 0.5f - size * 0.5f;
    r.w = size; r.h = size;
    LibguiFrame none;
    memset(&none, 0, sizeof none);
    libgui_open_layer(ui, libgui_id_from_name("hud.crosshair"), 1, r, none);
    LibguiLayout fill = column(0.0f, 0.0f);
    LibguiPaintFn paint;
    paint.paint = paint_crosshair;
    paint.drop_user = NULL;
    paint.user = &s->crosshair_drawn;
    libgui_add_leaf(ui, libgui_id_from_name("hud.crosshair.leaf"), fill, 0, paint);
    libgui_close_layer(ui);
}

static void pause_menu(LibguiUi* ui, HudState* s, int just_opened) {
    LibguiModalOptions opts;
    libgui_modal_options_default(&opts);
    opts.width = 280.0f;
    libgui_open_modal(ui, "hud.pause", "Paused", &opts);
    LibguiResponse resume = libgui_button_primary(ui, "Resume");
    LibguiResponse quit = libgui_button(ui, "Quit");
    LibguiModalResponse m = libgui_close_modal(ui);
    s->resume_rect = resume.rect;
    s->quit_rect = quit.rect;
    s->resume_focused = resume.focused;
    s->quit_focused = quit.focused;
    /* Escape closes it too, but not the press that opened it this frame. */
    if (resume.clicked || (m.cancelled && !just_opened)) s->paused = 0;
    if (quit.clicked) s->quit = 1;
}

void hud_frame(LibguiUi* ui, HudState* s, float width, float height) {
    s->crosshair_drawn = 0;
    /* Escape opens the menu; while it is up, the modal takes Escape itself
     * (m.cancelled), so one press never opens and closes it at once. */
    const int open_now = !s->paused && libgui_key_pressed(ui, LIBGUI_KEY_ESCAPE);
    if (open_now) s->paused = 1;
    health_bar(ui, s);
    if (s->paused) {
        pause_menu(ui, s, open_now);
    } else {
        memset(&s->resume_rect, 0, sizeof s->resume_rect);
        memset(&s->quit_rect, 0, sizeof s->quit_rect);
        s->resume_focused = s->quit_focused = 0;
        crosshair(ui, s, width, height);
    }
}

void console_frame(LibguiUi* ui, ConsoleState* s) {
    LibguiFrame screen;
    memset(&screen, 0, sizeof screen);
    screen.fill = rgba(0.04f, 0.10f, 0.12f, 1.0f);   /* opaque: it is the whole surface */
    libgui_open_container(ui, libgui_id_from_name("console"), column(14.0f, 8.0f), screen);
    char text[32];
    const float fuel = s->fuel < 0.0f ? 0.0f : s->fuel > 100.0f ? 100.0f : s->fuel;
    snprintf(text, sizeof text, "Fuel %d%%", (int)(fuel + 0.5f));
    libgui_label(ui, text);
    libgui_progress(ui, "", fuel / 100.0f);
    const LibguiResponse vent = libgui_button(ui, "Vent");
    if (vent.clicked) { s->fuel = 0.0f; ++s->vents; }
    libgui_close_container(ui);
}
