// ── ui.cpp — the title, the HUD, the pause menu and the game over ───────────
//
// Painted with libgui's C API on the UI the engine hands the game (eng_ui.h).
// Which screen is up decides the rest: the title, the pause menu and the game
// over pause the simulation (engSetSimulationPaused) and free the mouse; play
// captures it. A frame is built only when what it shows changed or libgui
// asks for one (engUiNeedsFrame), so a still HUD costs nothing.
//
// The menus are the game's own: a column of words, one selected. Up and Down
// (or W and S, or Tab) move the selection, Enter or Space takes it, the mouse
// selects what it is over and a click takes it. Escape pauses and resumes. A
// gamepad reaches them through engUiPushNav once the engine reads one.
#include "game.h"

#if LAST_ROTOR_UI
#include <libgui.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>

// stb_image for the title's picture, static so it cannot meet another copy.
#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#include <stb_image.h>
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

namespace rotor {

namespace {

// ── The look ────────────────────────────────────────────────────────────────
LibguiColor rgba(float r, float g, float b, float a) {
    LibguiColor c;
    c.r = r; c.g = g; c.b = b; c.a = a;
    return c;
}
LibguiColor withAlpha(LibguiColor c, float a) { c.a *= a; return c; }
const LibguiColor kInk = rgba(0.94f, 0.92f, 0.87f, 1);      // text
const LibguiColor kMuted = rgba(0.62f, 0.61f, 0.58f, 1);
const LibguiColor kAmber = rgba(0.97f, 0.63f, 0.22f, 1);    // the rescue flare: the one accent
const LibguiColor kBlood = rgba(0.86f, 0.18f, 0.14f, 1);
const LibguiColor kBlack = rgba(0, 0, 0, 1);
const LibguiColor kClear = rgba(0, 0, 0, 0);

LibguiRect rect(float x, float y, float w, float h) {
    LibguiRect r;
    r.x = x; r.y = y; r.w = w; r.h = h;
    return r;
}

LibguiLayout grow() {
    LibguiLayout l;
    std::memset(&l, 0, sizeof l);
    l.axis = 1;
    l.width.kind = LIBGUI_SIZE_GROW;  l.width.value = 1;
    l.height.kind = LIBGUI_SIZE_GROW; l.height.value = 1;
    return l;
}
LibguiLayout rowOf(float h) {
    LibguiLayout l = grow();
    l.height.kind = LIBGUI_SIZE_FIXED;
    l.height.value = h;
    return l;
}
LibguiFrame noFrame() {
    LibguiFrame f;
    std::memset(&f, 0, sizeof f);
    return f;
}

// Capitals spaced out, as a title or a label is set: each letter placed by
// its own width plus `tracking`. Returns the width drawn.
float spacedWidth(LibguiPainter* p, float size, const char* text, float tracking) {
    float w = 0;
    char one[2] = {0, 0};
    for (const char* c = text; *c; ++c) {
        one[0] = *c;
        float cw = 0, ch = 0;
        libgui_painter_measure(p, size, one, &cw, &ch);
        w += cw + (c[1] ? tracking : 0);
    }
    return w;
}
float spaced(LibguiPainter* p, float x, float y, float size, LibguiColor col, const char* text, float tracking,
             uint32_t align = 0) {   // 0 left, 1 centre, 2 right of x
    const float w = spacedWidth(p, size, text, tracking);
    if (align == 1) x -= w * 0.5f;
    else if (align == 2) x -= w;
    char one[2] = {0, 0};
    for (const char* c = text; *c; ++c) {
        one[0] = *c;
        float cw = 0, ch = 0;
        libgui_painter_measure(p, size, one, &cw, &ch);
        libgui_painter_text(p, x, y, size, col, one);
        x += cw + tracking;
    }
    return w;
}
float textWidth(LibguiPainter* p, float size, const char* text) {
    float w = 0, h = 0;
    libgui_painter_measure(p, size, text, &w, &h);
    return w;
}

// A fade from alpha `a0` to `a1` of `c` across r (axis 0 left to right, 1 top
// to bottom), in bands: libgui's gradient is exact only from an opaque or a
// clear colour, and a shade over the scene is neither at either end.
void fade(LibguiPainter* p, LibguiRect r, LibguiColor c, float a0, float a1, uint32_t axis) {
    // Fading in from clear is libgui's exact gradient. A fade from a colour is
    // built of layers, all anchored at the darker end and each shorter than the
    // last, with alphas chosen so the stack composites to the ramp. Bands side
    // by side would not do: libgui anti-aliases each edge, and two
    // half-covered edges meeting at a seam composite lighter than either band,
    // a line every band through a smooth sky. A layer's far edge has nothing
    // beside it, so it is one small step.
    if (a0 <= 0.0f) {
        libgui_painter_gradient(p, r, withAlpha(c, 0), withAlpha(c, a1), axis);
        return;
    }
    const bool fromStart = a0 >= a1;   // the dark end: the start of the axis, or its end
    const float hi = fromStart ? a0 : a1, lo = fromStart ? a1 : a0;
    // Not too many: a layer much fainter than 1/80 rounds its colour channels
    // apart in 8 bits (amber at 1/255 is (1, 1, 0): olive).
    const int n = std::clamp((int)(hi / 0.0125f), 8, 48);
    const float len = axis == 0 ? r.w : r.h;
    auto target = [&](int band) { return hi + (lo - hi) * (band + 0.5f) / n; };   // band 0 at the dark end
    float below = 0;   // what the layers already drawn composite to at the band being finished
    for (int k = n - 1; k >= 0; --k) {   // the longest layer first: it alone covers the far band
        const float want = target(k);
        const float alpha = below >= 1.0f ? 0.0f : 1.0f - (1.0f - want) / (1.0f - below);
        below = want;
        if (alpha <= 0.001f) continue;
        const float l = len * (k + 1) / n;
        LibguiRect layer = axis == 0 ? rect(fromStart ? r.x : r.x + r.w - l, r.y, l, r.h)
                                     : rect(r.x, fromStart ? r.y : r.y + r.h - l, r.w, l);
        libgui_painter_rect(p, layer, withAlpha(c, alpha), 0);
    }
}

// A key cap and what it does: [ENTER] CONFIRM.
float keyHint(LibguiPainter* p, float x, float y, const char* key, const char* what) {
    const float kw = std::max(26.0f, textWidth(p, 12, key) + 14);
    libgui_painter_rect_bordered(p, rect(x, y, kw, 22), rgba(1, 1, 1, 0.06f), 3, 1, withAlpha(kInk, 0.45f));
    libgui_painter_text_centered(p, rect(x, y, kw, 22), 12, kInk, key);
    const float ww = spaced(p, x + kw + 10, y + 4, 12, kMuted, what, 2);
    return kw + 10 + ww + 28;
}

// ── A painted leaf: its state copied to the heap, since libgui paints when
// the frame ends, after the builder has returned, and frees it after. ───────
template <class T>
struct Painted {
    T data;
    void (*fn)(LibguiPainter*, LibguiRect, const T&);
    static void paint(LibguiPainter* p, LibguiRect r, void* u) {
        const Painted* s = static_cast<const Painted*>(u);
        s->fn(p, r, s->data);
    }
    static void drop(void* u) { delete static_cast<Painted*>(u); }
};
// The returned pointer may be changed until the frame ends (a menu item marks
// itself selected once it knows the pointer is over it).
template <class T>
T* leaf(LibguiUi* ui, uint64_t id, LibguiLayout layout, bool interactive, const T& data,
        void (*fn)(LibguiPainter*, LibguiRect, const T&)) {
    auto* s = new Painted<T>{data, fn};
    LibguiPaintFn paint;
    paint.paint = &Painted<T>::paint;
    paint.drop_user = &Painted<T>::drop;
    paint.user = s;
    libgui_add_leaf(ui, id, layout, interactive ? 1 : 0, paint);
    return &s->data;
}
// Layers: libgui's C API stacks z 0 as a window, 1 above it (a popup) and 2
// above that, never interactive (a tooltip). Backdrops and the HUD are 0,
// built in the order they stack; menus are 1, over them.
constexpr uint32_t kBack = 0, kMenu = 1;

// A layer over the whole window holding one painted leaf.
template <class T>
void fullScreen(LibguiUi* ui, const char* id, uint32_t z, float w, float h, const T& data,
                void (*fn)(LibguiPainter*, LibguiRect, const T&)) {
    libgui_open_layer(ui, libgui_id_from_name(id), z, rect(0, 0, w, h), noFrame());
    leaf(ui, libgui_id_from_name(id) ^ 0x5bd1e995, grow(), false, data, fn);
    libgui_close_layer(ui);
}

// ── Menus: words in a column, one selected ──────────────────────────────────
struct Item {
    char label[32];
    bool selected;
    bool centred;
};
void paintItem(LibguiPainter* p, LibguiRect r, const Item& it) {
    const float size = 24, tracking = 5;
    const float ty = r.y + (r.h - size * 1.2f) * 0.5f;
    if (it.centred) {
        const float w = spacedWidth(p, size, it.label, tracking);
        const float cx = r.x + r.w * 0.5f;
        if (it.selected) {
            fade(p, rect(cx - w * 0.5f - 60, r.y + 4, w * 0.5f + 60, r.h - 8), kAmber, 0, 0.16f, 0);
            fade(p, rect(cx, r.y + 4, w * 0.5f + 60, r.h - 8), kAmber, 0.16f, 0, 0);
            libgui_painter_chevron(p, rect(cx - w * 0.5f - 36, r.y, 16, r.h), 9, 3, kAmber);
            libgui_painter_chevron(p, rect(cx + w * 0.5f + 20, r.y, 16, r.h), 9, 2, kAmber);
        }
        spaced(p, cx, ty, size, it.selected ? kInk : kMuted, it.label, tracking, 1);
        return;
    }
    if (it.selected) {
        fade(p, rect(r.x, r.y + 4, r.w, r.h - 8), kAmber, 0.20f, 0, 0);
        libgui_painter_rect(p, rect(r.x, r.y + 4, 4, r.h - 8), kAmber, 0);
    }
    spaced(p, r.x + 24, ty, size, it.selected ? kInk : kMuted, it.label, tracking);
}

// One menu's frame: `labels` in a column at `area`. Returns the item taken
// this frame, or -1. `sel` is the selection, kept between frames.
int menu(LibguiUi* ui, const char* id, LibguiRect area, const char* const* labels, int count, int& sel,
         bool centred) {
    sel = std::clamp(sel, 0, count - 1);
    // The keyboard first, so this frame paints where it moved to.
    const bool down = libgui_key_pressed(ui, LIBGUI_KEY_ARROW_DOWN) || libgui_key_pressed(ui, LIBGUI_KEY_LETTER('S')) ||
                      libgui_key_pressed(ui, LIBGUI_KEY_TAB);
    const bool up = libgui_key_pressed(ui, LIBGUI_KEY_ARROW_UP) || libgui_key_pressed(ui, LIBGUI_KEY_LETTER('W'));
    if (down) sel = (sel + 1) % count;
    if (up) sel = (sel + count - 1) % count;
    int taken = -1;
    if (libgui_key_pressed(ui, LIBGUI_KEY_ENTER) || libgui_key_pressed(ui, LIBGUI_KEY_NUMPAD_ENTER) ||
        libgui_key_pressed(ui, LIBGUI_KEY_SPACE))
        taken = sel;

    libgui_open_layer(ui, libgui_id_from_name(id), kMenu, area, noFrame());
    LibguiLayout col = grow();
    col.gap = 2;
    libgui_open_container(ui, libgui_id_from_name(id) ^ 0x9e3779b9, col, noFrame());
    Item* items[8] = {};
    for (int i = 0; i < count && i < 8; ++i) {
        Item it{};
        std::snprintf(it.label, sizeof it.label, "%s", labels[i]);
        it.centred = centred;
        const uint64_t iid = libgui_id_from_name(id) + 1 + (uint64_t)i;
        items[i] = leaf(ui, iid, rowOf(54), true, it, paintItem);
        const LibguiResponse r = libgui_interact(ui, iid);
        if (r.hovered) sel = i;
        if (r.clicked) taken = i;
    }
    for (int i = 0; i < count && i < 8; ++i) items[i]->selected = i == sel;
    libgui_close_container(ui);
    libgui_close_layer(ui);
    return taken;
}

// ── The title ───────────────────────────────────────────────────────────────
// The picture decoded and handed to the engine once, the first time the title
// is built. Without it (missing, or no renderer draws UI images) the title
// stands over the square from its own camera.
void loadTitleImage(Game& g) {
    UiState& u = g.ui;
    if (u.titleTried) return;
    u.titleTried = true;
    const char* path = LAST_ROTOR_ASSETS "/title.jpg";
    int w = 0, h = 0, n = 0;
    stbi_uc* px = stbi_load(path, &w, &h, &n, 4);
    if (!px) {
        std::fprintf(stderr, "last_rotor: the title's picture %s did not load (%s); the square stands in\n", path,
                     stbi_failure_reason());
        return;
    }
    EngUiImageDesc d = ENG_INIT(EngUiImageDesc);
    d.width = (uint32_t)w;
    d.height = (uint32_t)h;
    d.pixels = px;
    EngUiImage image = 0;
    if (ok(engUiCreateImage(g.world.get(), &d, &image), "the title's picture")) {
        u.titleImage = image;
        u.titleAspect = (float)w / (float)h;
    }
    stbi_image_free(px);
}

struct Backdrop { EngUiImage image; float aspect; };
void paintTitle(LibguiPainter* p, LibguiRect r, const Backdrop& b) {
    if (b.image) {
        // The picture covers the screen, cropped to its middle, never stretched.
        const float screen = r.w / r.h;
        float u0 = 0, v0 = 0, u1 = 1, v1 = 1;
        if (b.aspect > screen) { const float k = screen / b.aspect; u0 = (1 - k) * 0.5f; u1 = 1 - u0; }
        else                   { const float k = b.aspect / screen; v0 = (1 - k) * 0.5f; v1 = 1 - v0; }
        libgui_painter_image_uv(p, r, b.image, u0, v0, u1, v1, 0, rgba(1, 1, 1, 1));
    }
    // Dark at the left where the words are, and at the foot. A daylight
    // photograph needs more of it than the night square does.
    libgui_painter_rect(p, r, rgba(0, 0, 0, b.image ? 0.42f : 0.35f), 0);
    fade(p, rect(r.x, r.y, r.w * 0.75f, r.h), kBlack, 0.8f, 0, 0);
    fade(p, rect(r.x, r.y + r.h * 0.6f, r.w, r.h * 0.4f), kBlack, 0, 0.75f, 1);
    const float x = r.x + r.w * 0.08f;
    float y = r.y + r.h * 0.22f;
    spaced(p, x + 2, y, 13, kAmber, "THE TOWN IS LOST", 6);
    y += 34;
    spaced(p, x, y, 30, kInk, "THE LAST", 14);
    y += 36;
    spaced(p, x - 4, y, 104, kInk, "ROTOR", 18);
    y += 138;
    libgui_painter_rect(p, rect(x, y, 72, 3), kAmber, 0);
    y += 20;
    libgui_painter_text(p, x, y, 17, kMuted, "Get out of the town. Reach the base. Catch the last helicopter out.");
    // The foot: what the keys do, and what this is.
    const float fy = r.y + r.h - 54;
    float hx = x;
    hx += keyHint(p, hx, fy, "W S", "SELECT");
    keyHint(p, hx, fy, "ENTER", "CONFIRM");
    spaced(p, r.x + r.w - r.w * 0.08f, fy + 4, 12, withAlpha(kMuted, 0.8f), "GREY BOX BUILD", 3, 2);
}

void title(LibguiUi* ui, Game& g, float w, float h) {
    fullScreen(ui, "title.back", kBack, w, h, Backdrop{g.ui.titleImage, g.ui.titleAspect}, paintTitle);
    static const char* const kItems[] = {"PLAY", "QUIT"};
    const int taken = menu(ui, "title.menu", rect(w * 0.08f - 24, h * 0.22f + 258, 360, 2 * 56), kItems, 2, g.ui.sel, false);
    if (taken == 0) {
        g.ui.screen = Screen::Playing;
        g.restart = g.played;   // the first Play starts the world as it is
    }
    if (taken == 1) g.ui.quit = true;
}

// ── The pause menu ──────────────────────────────────────────────────────────
struct PauseView { int kills; int health; };
void paintPause(LibguiPainter* p, LibguiRect r, const PauseView& v) {
    libgui_painter_rect(p, r, rgba(0, 0, 0, 0.5f), 0);
    fade(p, rect(r.x, r.y, r.w * 0.6f, r.h), kBlack, 0.75f, 0, 0);
    const float x = r.x + r.w * 0.08f;
    float y = r.y + r.h * 0.22f;
    spaced(p, x + 2, y, 13, kAmber, "THE SQUARE", 6);
    y += 30;
    spaced(p, x, y, 64, kInk, "PAUSED", 14);
    y += 92;
    libgui_painter_rect(p, rect(x, y, 72, 3), kAmber, 0);
    // The objective and the run so far, at the foot.
    const float fy = r.y + r.h - 170;
    libgui_painter_rect(p, rect(x, fy, 3, 40), kAmber, 0);
    spaced(p, x + 16, fy, 12, kAmber, "OBJECTIVE", 4);
    libgui_painter_text(p, x + 16, fy + 18, 17, kInk, "Survive the square. Find the way out.");
    char n[16];
    std::snprintf(n, sizeof n, "%d", v.kills);
    spaced(p, x + 16, fy + 62, 12, kMuted, "KILLED", 3);
    libgui_painter_text(p, x + 16, fy + 78, 22, kInk, n);
    std::snprintf(n, sizeof n, "%d", v.health);
    spaced(p, x + 116, fy + 62, 12, kMuted, "HEALTH", 3);
    libgui_painter_text(p, x + 116, fy + 78, 22, kInk, n);
    const float hy = r.y + r.h - 54;
    float hx = x;
    hx += keyHint(p, hx, hy, "W S", "SELECT");
    hx += keyHint(p, hx, hy, "ENTER", "CONFIRM");
    keyHint(p, hx, hy, "ESC", "RESUME");
}

void pauseMenu(LibguiUi* ui, Game& g, float w, float h, bool justOpened) {
    fullScreen(ui, "pause.back", kBack, w, h, PauseView{g.player.kills, (int)(g.player.health + 0.5f)}, paintPause);
    static const char* const kItems[] = {"RESUME", "RESTART", "QUIT TO TITLE", "QUIT GAME"};
    const int taken = menu(ui, "pause.menu", rect(w * 0.08f - 24, h * 0.22f + 140, 380, 4 * 56), kItems, 4, g.ui.sel, false);
    // Escape resumes, but not the press that paused this frame.
    if (taken == 0 || (!justOpened && libgui_key_pressed(ui, LIBGUI_KEY_ESCAPE))) g.ui.screen = Screen::Playing;
    if (taken == 1) g.ui.screen = Screen::Playing, g.restart = true;
    if (taken == 2) g.ui.screen = Screen::Title;
    if (taken == 3) g.ui.quit = true;
}

// ── The game over ───────────────────────────────────────────────────────────
struct DeadView { int kills; };
void paintDead(LibguiPainter* p, LibguiRect r, const DeadView& v) {
    libgui_painter_rect(p, r, rgba(0.10f, 0.0f, 0.0f, 0.55f), 0);
    const float edge = r.h * 0.35f;
    fade(p, rect(r.x, r.y, r.w, edge), kBlack, 0.8f, 0, 1);
    fade(p, rect(r.x, r.y + r.h - edge, r.w, edge), kBlack, 0, 0.8f, 1);
    const float cx = r.x + r.w * 0.5f;
    float y = r.y + r.h * 0.3f;
    spaced(p, cx, y, 96, rgba(0.88f, 0.22f, 0.17f, 1), "GAME OVER", 20, 1);
    y += 128;
    char line[48];
    std::snprintf(line, sizeof line, "%d INFECTED KILLED", v.kills);
    spaced(p, cx, y, 15, kMuted, line, 5, 1);
}

void gameOver(LibguiUi* ui, Game& g, float w, float h) {
    fullScreen(ui, "dead.back", kBack, w, h, DeadView{g.player.kills}, paintDead);
    static const char* const kItems[] = {"TRY AGAIN", "QUIT TO TITLE"};
    const int taken = menu(ui, "dead.menu", rect(w * 0.5f - 220, h * 0.3f + 190, 440, 2 * 56), kItems, 2, g.ui.sel, true);
    if (taken == 0) g.restart = true;
    if (taken == 1) g.ui.screen = Screen::Title;
}

// ── The HUD ─────────────────────────────────────────────────────────────────
struct HudView {
    float health, maxHealth;
    int magazine, magazineSize, reserve;
    float reload;     // 0..1 while reloading, else < 0
    int kills;
    float hurt;       // 0..1: the red at the edges, after a hit
};

void paintHud(LibguiPainter* p, LibguiRect r, const HudView& v) {
    const float m = 32;
    const float W = r.w, H = r.h, x0 = r.x, y0 = r.y;
    char t[32];

    // Hurt: red at the edges, fading after a hit, and a little while low.
    const float low = v.health < v.maxHealth * 0.3f ? 0.35f : 0.0f;
    const float red = std::min(1.0f, v.hurt * 0.55f + low);
    if (red > 0.01f) {
        fade(p, rect(x0, y0, W * 0.18f, H), kBlood, red, 0, 0);
        fade(p, rect(x0 + W * 0.82f, y0, W * 0.18f, H), kBlood, 0, red, 0);
        fade(p, rect(x0, y0, W, H * 0.2f), kBlood, red, 0, 1);
        fade(p, rect(x0, y0 + H * 0.8f, W, H * 0.2f), kBlood, 0, red, 1);
    }
    // Shade under the edges that carry text.
    fade(p, rect(x0, y0 + H - 170, W, 170), kBlack, 0, 0.55f, 1);
    fade(p, rect(x0, y0, W, 110), kBlack, 0.45f, 0, 1);

    // The objective, top left.
    libgui_painter_rect(p, rect(x0 + m, y0 + m, 3, 40), kAmber, 0);
    spaced(p, x0 + m + 14, y0 + m, 12, kAmber, "OBJECTIVE", 4);
    libgui_painter_text(p, x0 + m + 14, y0 + m + 18, 17, kInk, "Survive the square. Find the way out.");

    // Kills, top right.
    std::snprintf(t, sizeof t, "%d", v.kills);
    const float kw = textWidth(p, 30, t);
    libgui_painter_text(p, x0 + W - m - kw, y0 + m + 10, 30, kInk, t);
    spaced(p, x0 + W - m - kw - 14, y0 + m + 22, 12, kMuted, "KILLED", 3, 2);

    // Health, bottom left: the number and ten segments.
    const float frac = std::clamp(v.health / v.maxHealth, 0.0f, 1.0f);
    const LibguiColor hc = frac < 0.25f ? kBlood : frac < 0.5f ? kAmber : kInk;
    const float by = y0 + H - m;
    spaced(p, x0 + m, by - 66, 12, kMuted, "HEALTH", 3);
    std::snprintf(t, sizeof t, "%d", (int)(v.health + 0.5f));
    libgui_painter_text(p, x0 + m, by - 50, 40, hc, t);
    const float segW = 22, gap = 4, barX = x0 + m + 92, barY = by - 24, segH = 8;
    for (int i = 0; i < 10; ++i) {
        const float sx = barX + i * (segW + gap);
        libgui_painter_rect(p, rect(sx, barY, segW, segH), rgba(1, 1, 1, 0.12f), 1);
        const float fill = std::clamp(frac * 10 - i, 0.0f, 1.0f);
        if (fill > 0) libgui_painter_rect(p, rect(sx, barY, segW * fill, segH), hc, 1);
    }

    // Ammunition, bottom right: the magazine large, the reserve beside it,
    // a pip a round, and what to do when it is empty.
    const float rx = x0 + W - m;
    std::snprintf(t, sizeof t, "/ %d", v.reserve);
    const float resW = textWidth(p, 20, t);
    libgui_painter_text(p, rx - resW, by - 42, 20, kMuted, t);
    char mag[8];
    std::snprintf(mag, sizeof mag, "%d", v.magazine);
    const float magW = textWidth(p, 46, mag);
    libgui_painter_text(p, rx - resW - 10 - magW, by - 60, 46, v.magazine == 0 ? kBlood : kInk, mag);
    spaced(p, rx, by - 84, 12, kMuted, "PISTOL", 3, 2);
    const float pipW = 4, pipGap = 3;
    for (int i = 0; i < v.magazineSize; ++i) {
        const float px = rx - (v.magazineSize - i) * (pipW + pipGap) + pipGap;
        libgui_painter_rect(p, rect(px, by - 10, pipW, 10), i < v.magazine ? kInk : rgba(1, 1, 1, 0.15f), 1);
    }
    if (v.reload >= 0) {
        const float bw = 150;
        libgui_painter_rect(p, rect(rx - bw, by + 6, bw, 3), rgba(1, 1, 1, 0.15f), 0);
        libgui_painter_rect(p, rect(rx - bw, by + 6, bw * v.reload, 3), kAmber, 0);
        spaced(p, rx - bw - 12, by + 1, 11, kAmber, "RELOADING", 3, 2);
    } else if (v.magazine == 0) {
        spaced(p, rx, by + 4, 11, kBlood, v.reserve > 0 ? "PRESS R TO RELOAD" : "OUT OF AMMUNITION", 3, 2);
    }

    // The crosshair: four strokes and a dot, outlined so it reads on light.
    const float cx = x0 + W * 0.5f, cy = y0 + H * 0.5f, g = 5, l = 8;
    const LibguiColor shadow = rgba(0, 0, 0, 0.55f);
    const LibguiColor ink = rgba(1, 1, 1, 0.9f);
    for (int pass = 0; pass < 2; ++pass) {
        const float wdt = pass == 0 ? 4.0f : 2.0f;
        const LibguiColor c = pass == 0 ? shadow : ink;
        libgui_painter_line(p, cx - g - l, cy, cx - g, cy, wdt, c);
        libgui_painter_line(p, cx + g, cy, cx + g + l, cy, wdt, c);
        libgui_painter_line(p, cx, cy - g - l, cx, cy - g, wdt, c);
        libgui_painter_line(p, cx, cy + g, cx, cy + g + l, wdt, c);
    }
    libgui_painter_rect(p, rect(cx - 1.5f, cy - 1.5f, 3, 3), ink, 1.5f);
}

HudView hudView(const Game& g) {
    const Player& p = g.player;
    HudView v;
    v.health = p.health < 0 ? 0 : p.health;
    v.maxHealth = tune::kPlayerHealth;
    v.magazine = p.magazine;
    v.magazineSize = tune::kMagazine;
    v.reserve = p.reserve;
    v.reload = p.reloadLeft > 0 ? 1.0f - p.reloadLeft / tune::kReloadSeconds : -1.0f;
    v.kills = p.kills;
    v.hurt = g.ui.hurt;
    return v;
}

// What the frame shows, to build only when it changes: the reload bar and
// the red after a hit in 1/32 steps, so they move while they move.
uint64_t frameKey(const Game& g, float width, float height) {
    const HudView v = hudView(g);
    uint64_t k = 1469598103934665603ull;
    auto mix = [&k](uint64_t x) { k = (k ^ x) * 1099511628211ull; };
    mix((uint64_t)g.ui.screen);
    mix((uint64_t)g.ui.sel);
    mix((uint64_t)(v.health + 0.5f));
    mix((uint64_t)v.magazine);
    mix((uint64_t)v.reserve);
    mix((uint64_t)(int64_t)(v.reload * 32));
    mix((uint64_t)v.kills);
    mix((uint64_t)(v.hurt * 32));
    mix((uint64_t)width);
    mix((uint64_t)height);
    return k;
}

}  // namespace

void uiFrame(Game& g) {
    EngWorld* w = g.world.get();
    UiState& u = g.ui;
    if (!u.available) return;

    // The red after a hit: full when health drops, gone in 0.6 s.
    using clock = std::chrono::steady_clock;
    const auto now = clock::now();
    const float dt = u.lastFrame.time_since_epoch().count() ? std::chrono::duration<float>(now - u.lastFrame).count() : 0.0f;
    u.lastFrame = now;
    if (g.player.health < u.lastHealth) u.hurt = 1.0f;
    u.lastHealth = g.player.health;
    u.hurt = std::max(0.0f, u.hurt - dt / 0.6f);

    if (u.screen == Screen::Playing) g.played = true;
    // The player died: the game over. Alive again (Try again, or Space in the
    // simulation): back to play.
    if (u.screen == Screen::Playing && g.player.dead) u.screen = Screen::Dead;
    if (u.screen == Screen::Dead && !g.player.dead && !g.restart) u.screen = Screen::Playing;

    EngBool needed = ENG_FALSE;
    if (engUiNeedsFrame(w, &needed) != ENG_OK) {
        u.available = false;   // no window, or no game UI in this build: none shown
        return;
    }
    if (u.screen == Screen::Title && !u.titleTried) {
        loadTitleImage(g);
        needed = ENG_TRUE;   // the title shows it at once
    }
    if (!needed && frameKey(g, u.width, u.height) == u.lastKey) return;
    EngUiFrame f = ENG_INIT(EngUiFrame);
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
    if (u.screen != u.shown) u.sel = 0;   // a new menu starts at its first item
    u.shown = u.screen;
    switch (u.screen) {
    case Screen::Title: title(f.ui, g, f.width, f.height); break;
    case Screen::Playing: fullScreen(f.ui, "hud", kBack, f.width, f.height, hudView(g), paintHud); break;
    case Screen::Paused: pauseMenu(f.ui, g, f.width, f.height, justPaused); break;   // its own stats: no HUD under it
    case Screen::Dead: gameOver(f.ui, g, f.width, f.height); break;
    }
    engUiEndFrame(w);
    // A screen changed: build again next frame, so the new one shows at once.
    u.lastKey = u.screen == before ? frameKey(g, f.width, f.height) : 0;
}

// What the screen asks of the engine: paused or not, the mouse captured or
// not, which camera looks. The program's loop and the kit's UI system (the
// editor's Play) both call it after uiFrame.
void applyScreen(Game& g) {
    EngWorld* w = g.world.get();
    const Screen s = g.ui.screen;
    // The game over pauses too: the zombies stop when the player dies, so a
    // running simulation only redrew one picture (5 % of a core). Try again
    // resumes it, since the respawn happens in a step.
    const bool paused = s == Screen::Title || s == Screen::Paused || (s == Screen::Dead && !g.restart);
    if ((engIsSimulationPaused(w) == ENG_TRUE) != paused) {
        // Before the first step there is no simulation to pause: the first
        // frame's step runs, and the next frame pauses it.
        const EngResult r = engSetSimulationPaused(w, paused ? ENG_TRUE : ENG_FALSE);
        if (r != ENG_ERROR_UNSUPPORTED) ok(r, "pause or resume");
    }
    // The title looks over the square from its own camera; play, through the eyes.
    const bool fromTitle = s == Screen::Title;
    auto primary = [&](EngEntity e, bool on) {
        eng::Entity en = g.world.entity(e);
        eng::Result<EngCamera> c = en.get(g.camera);
        if (c && (c->is_primary != 0) != on) {
            c->is_primary = on ? 1 : 0;
            en.set(g.camera, *c);
        }
    };
    if (g.titleCamera) {
        primary(g.titleCamera, fromTitle);
        primary(g.player.camera, !fromTitle);
    }
    const bool capture = s == Screen::Playing;
    if ((engIsCursorCaptured(w) == ENG_TRUE) != capture) engSetCursorCaptured(w, capture ? ENG_TRUE : ENG_FALSE);
}

}  // namespace rotor

#else   // a build without game UI: no screens, and the window's title is the HUD (main.cpp)

namespace rotor {
void uiFrame(Game&) {}
void applyScreen(Game&) {}
}  // namespace rotor

#endif
