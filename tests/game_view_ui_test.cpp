// game_view_ui_test — the game's screen UI on the editor's Game View, in
// pixels.
//
// In the editor the game's screen is the Game View, so the UI a game builds
// (eng_ui.h) is drawn over the Game View's target, not the window's
// backbuffer. An offscreen renderer draws a Game View (its clear colour,
// green) and a screen UI over it (the left half filled red, the right half
// empty); the Game View is read back:
//
//   1. the target is the size setGameViewSize gave, not the Scene View's
//   2. the UI is on it: red at the left, the view's green through the right
//   3. a new size remakes the target, and the UI still covers its left half
//   4. with the screen UI back on the backbuffer, the Game View has none
//
// No GPU: skipped (77).
#include <cstdio>
#include <fstream>
#include <iterator>
#include <vector>

#include <flecs.h>
#include <libgui.h>

#include "animation/skeleton_registry.h"
#include "render/asset_registry.h"
#include "render/material_registry.h"
#include "render/renderer.h"
#include "render/texture_registry.h"
#include "render/view_math.h"

#ifndef LIBGUI_FONT_PATH
#error "LIBGUI_FONT_PATH: the build passes the bundled font's path"
#endif

namespace {

constexpr int kSkip = 77;
int g_failures = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("  FAIL  " __VA_ARGS__); std::printf("\n"); ++g_failures; } \
                           else { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); } } while (0)

LibguiLayout grow(int axis) {
    LibguiLayout l{};
    l.axis = (uint8_t)axis;
    l.width.kind = LIBGUI_SIZE_GROW;  l.width.value = 1.0f;
    l.height.kind = LIBGUI_SIZE_GROW; l.height.value = 1.0f;
    return l;
}

// The screen, w x h units at `scale`: its left half red, its right half empty.
void build(LibguiUi* ui, float w, float h, float scale) {
    libgui_begin_frame(ui, w, h, scale, 1.0f / 60.0f);
    libgui_open_container(ui, libgui_id_from_name("row"), grow(0), LibguiFrame{});
    LibguiFrame red{};
    red.fill.r = 0.9f; red.fill.g = 0.1f; red.fill.b = 0.1f; red.fill.a = 1.0f;
    libgui_open_container(ui, libgui_id_from_name("left"), grow(1), red);
    libgui_close_container(ui);
    libgui_open_container(ui, libgui_id_from_name("right"), grow(1), LibguiFrame{});
    libgui_close_container(ui);
    libgui_close_container(ui);
    libgui_end_frame(ui);
}

struct Px { int r, g, b; };

// Frames, each with the Game View drawn and the UI submitted, until the read
// back hands one over. w x h: what it should be.
bool capture(Renderer& r, LibguiUi* ui, int w, int h, std::vector<uint8_t>& out) {
    float view[16], proj[16];
    viewmath::lookAt(view, {0, 0, 0}, {0, 0, -1}, {0, 1, 0});
    viewmath::perspective(proj, 50.0f, (float)w / (float)h, 0.1f, 50.0f, r.homogeneousDepth());
    const float green[4] = {0.1f, 0.8f, 0.1f, 1.0f};
    auto frame = [&] { r.renderGameView(view, proj, green, nullptr); r.submitUi(ui); r.frame(); };
    for (int i = 0; i < 3; ++i) frame();
    out.assign((size_t)w * h * 4, 0);
    for (int i = 0; i < 16; ++i) {
        uint64_t size = out.size();
        const EngResult res = r.readPixels(DisplayView::Game, out.data(), &size);
        if (res == ENG_OK) return size == out.size();
        if (res == ENG_ERROR_BUFFER_TOO_SMALL) { std::printf("  (the Game View is %llu bytes)\n", (unsigned long long)size); return false; }
        if (res != ENG_NOT_READY) return false;
        frame();
    }
    return false;
}

Px at(const std::vector<uint8_t>& img, int w, int x, int y) {
    const size_t i = ((size_t)y * w + x) * 4;
    return {img[i], img[i + 1], img[i + 2]};
}
bool reddish(Px p) { return p.r > 150 && p.g < 90 && p.b < 90; }
bool greenish(Px p) { return p.g > 120 && p.r < p.g - 40 && p.b < p.g - 40; }

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("game_view_ui_test\n");
    std::ifstream ff(LIBGUI_FONT_PATH, std::ios::binary);
    std::vector<uint8_t> font((std::istreambuf_iterator<char>(ff)), std::istreambuf_iterator<char>());
    if (font.empty()) { std::printf("  FAIL  cannot read %s\n", LIBGUI_FONT_PATH); return 1; }

    flecs::world world;
    AssetRegistry assets;
    TextureRegistry textures;
    MaterialRegistry materials;
    SkeletonRegistry skeletons;
    Renderer r;
    r.setOffscreen(true);
    if (!r.init(nullptr, 256, 256, world, assets, textures, materials, skeletons)) {
        std::printf("  skip  no GPU device here: %s\n", r.initError().c_str());
        return kSkip;
    }
    LibguiUi* ui = libgui_ui_new(font.data(), font.size());
    if (!ui) { std::printf("  FAIL  a libgui Ui\n"); return 1; }

    // The game's screen: 160 x 90 units at 2 pixels a unit, a 320 x 180 target.
    r.setGameViewSize(320, 180);
    CHECK(r.gameViewW() == 320 && r.gameViewH() == 180 && r.sceneW() == 256, "the Game View's own size, not the scene's");
    CHECK(!r.prepareUi(ui), "offscreen, the screen UI has nowhere to go");
    r.setScreenUiOnGameView(true);
    CHECK(r.prepareUi(ui), "until the screen is the Game View");

    std::vector<uint8_t> img;
    build(ui, 160, 90, 2.0f);
    CHECK(capture(r, ui, 320, 180, img), "the Game View is read back at 320 x 180");
    if (!img.empty()) {
        const Px left = at(img, 320, 40, 90), right = at(img, 320, 280, 90);
        CHECK(reddish(left), "the UI's red at the left (%d %d %d)", left.r, left.g, left.b);
        CHECK(greenish(right), "the view's green through the empty right (%d %d %d)", right.r, right.g, right.b);
    }

    r.setGameViewSize(200, 100);
    build(ui, 100, 50, 2.0f);
    CHECK(capture(r, ui, 200, 100, img), "a new size: the target remade at 200 x 100");
    if (!img.empty()) {
        const Px left = at(img, 200, 49, 50), right = at(img, 200, 151, 50);
        CHECK(reddish(left) && greenish(right), "the UI still its left half (%d %d %d | %d %d %d)", left.r, left.g,
              left.b, right.r, right.g, right.b);
    }

    r.setScreenUiOnGameView(false);
    CHECK(capture(r, ui, 200, 100, img), "the screen UI back on the backbuffer");
    if (!img.empty()) {
        const Px left = at(img, 200, 49, 50);
        CHECK(greenish(left), "the Game View has none of it (%d %d %d)", left.r, left.g, left.b);
    }

    r.releaseUi(ui);
    libgui_ui_free(ui);
    r.shutdown();
    std::printf(g_failures ? "FAILED: %d\n" : "all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
