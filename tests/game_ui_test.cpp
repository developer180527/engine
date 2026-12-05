// ── game_ui_test — a game's UI on libgui, driven three ways (WO-067) ────────
//
// The sample HUD (samples/hud_game/hud.c) on the runtime's GameUi
// (src/runtime/ui/game_ui.h), with no window and no GPU: input goes in as the
// window would deliver it (runtime/platform/ui_input.h), or as a gamepad's
// navigation (UiNav), and the HUD's state says what libgui did with it.
//
//   1. the HUD: health, crosshair, no pause menu, the pointer not wanted
//   2. the keyboard: Escape opens the menu with Resume focused; Tab reaches
//      Quit; Space presses it; Escape in the menu closes it
//   3. the mouse: a click on Resume closes the menu; over the menu the
//      pointer is wanted, so the game would leave that click alone
//   4. a gamepad: Back opens the menu, Next moves to Quit, Accept presses it,
//      Back closes it — every control is a focus stop on every OS
//   5. the frame: one begun and not ended is ended at the frame's end;
//      a second begin is refused
//   6. idle: a still HUD, built only when needsFrame says so, is not built at
//      all; input, a resize or a gamepad move asks for one frame, and the cost
//      of an idle frame is a small part of a built one (WO-067 step 4)
#include "runtime/ui/game_ui.h"
#include "runtime/platform/ui_input.h"

#include "../samples/hud_game/hud.h"

#include <libgui.h>

#include <chrono>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <vector>

#ifndef LIBGUI_FONT_PATH
#error "LIBGUI_FONT_PATH: the build passes the bundled font's path"
#endif

static int g_failures = 0;
#define CHECK(c, ...) do { if (c) { std::printf("  ok    "); std::printf(__VA_ARGS__); std::printf("\n"); } \
    else { std::printf("  FAIL  "); std::printf(__VA_ARGS__); std::printf("\n"); ++g_failures; } } while (0)

namespace {

constexpr float kW = 1280.0f, kH = 720.0f;

struct Rig {
    GameUi& ui;
    HudState hud{};
    // One engine frame: input queued before it, the HUD built, the frame done.
    void frame() {
        LibguiUi* u = ui.beginFrame(kW, kH, 1.0f);
        if (!u) return;
        hud_frame(u, &hud, kW, kH);
        ui.endFrame();
        ui.frameDone();
    }
    void frames(int n) { for (int i = 0; i < n; ++i) frame(); }
    void key(Key k, bool shift = false) {
        for (bool down : {true, false}) {
            std::vector<uiin::Event> ev(1);
            ev[0].kind = uiin::EventKind::Key;
            ev[0].key = k;
            ev[0].pressed = down;
            ev[0].mods.shift = shift;
            ui.pushEvents(ev);
            frame();
        }
    }
    void click(float x, float y) {
        std::vector<uiin::Event> ev(1);
        ev[0].kind = uiin::EventKind::PointerMoved;
        ev[0].x = x; ev[0].y = y;
        ui.pushEvents(ev);
        frame();
        for (bool down : {true, false}) {
            std::vector<uiin::Event> b(1);
            b[0].kind = uiin::EventKind::PointerButton;
            b[0].button = uiin::PointerButton::Primary;
            b[0].pressed = down;
            b[0].x = x; b[0].y = y;
            ui.pushEvents(b);
            frame();
        }
    }
    // One engine frame as a game that keeps its HUD still would run it: built
    // only when libgui needs it (the HUD's numbers do not change here).
    bool idleFrame() {
        const bool build = ui.needsFrame(kW, kH, 1.0f);
        if (build) frame();
        else ui.frameDone();
        return build;
    }
    // Idle frames until libgui needs none (a hover or focus may want one more).
    int settle() {
        int built = 0;
        for (int i = 0; i < 30; ++i) built += idleFrame() ? 1 : 0;
        return built;
    }
    void nav(UiNav n) {
        ui.pushNav(n, true);
        frame();
        ui.pushNav(n, false);
        frame();
    }
};

float cx(const LibguiRect& r) { return r.x + r.w * 0.5f; }
float cy(const LibguiRect& r) { return r.y + r.h * 0.5f; }

}  // namespace

int main() {
    std::printf("game_ui_test: the sample HUD on GameUi, by keyboard, mouse and gamepad\n");
    std::ifstream f(LIBGUI_FONT_PATH, std::ios::binary);
    std::vector<uint8_t> font((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (font.empty()) { std::printf("  FAIL  cannot read %s\n", LIBGUI_FONT_PATH); return 1; }

    GameUi ui(nullptr, nullptr, font.data(), font.size());
    CHECK(ui.ok(), "a GameUi with the bundled font (%s)", ui.error().c_str());
    if (!ui.ok()) return 1;
    CHECK(!ui.drawn(), "with no renderer it is built and not drawn");
    {
        GameUi bad(nullptr, nullptr, "not a font", 10);
        CHECK(!bad.ok() && !bad.error().empty(), "a font libgui refuses is said by name: %s", bad.error().c_str());
        CHECK(bad.beginFrame(kW, kH, 1.0f) == nullptr, "and no frame begins on it");
    }

    Rig rig{ui};
    rig.hud.health = 75.0f;

    // 1. The HUD
    rig.frames(2);
    CHECK(rig.hud.crosshair_drawn && !rig.hud.paused, "the crosshair is drawn and the menu is not up");
    CHECK(!ui.wantsPointer() && !ui.wantsKeyboard(), "the HUD wants neither the pointer nor the keys");
    CHECK(ui.framesBuilt() == 2, "two frames built (%llu)", (unsigned long long)ui.framesBuilt());

    // 2. The keyboard
    rig.key(Key::Escape);
    rig.frames(2);
    CHECK(rig.hud.paused && !rig.hud.crosshair_drawn, "Escape opens the menu, over the crosshair");
    CHECK(rig.hud.resume_focused, "the keyboard starts on Resume");
    CHECK(rig.hud.resume_rect.w > 0 && rig.hud.quit_rect.w > 0, "Resume and Quit are laid out");
    rig.key(Key::Tab);
    rig.frame();
    CHECK(rig.hud.quit_focused && !rig.hud.resume_focused, "Tab moves to Quit");
    rig.key(Key::Tab, true);
    rig.frame();
    CHECK(rig.hud.resume_focused, "Shift+Tab moves back to Resume");
    rig.key(Key::Escape);
    rig.frame();
    CHECK(!rig.hud.paused && rig.hud.crosshair_drawn, "Escape in the menu closes it");
    rig.key(Key::Escape);
    rig.frame();
    rig.key(Key::Tab);
    rig.key(Key::Space);
    rig.frame();
    CHECK(rig.hud.quit == 1, "Tab to Quit, Space presses it");

    // 3. The mouse
    rig.hud.quit = 0;
    rig.frames(2);
    CHECK(rig.hud.paused, "the menu is still up");
    const LibguiRect resume = rig.hud.resume_rect;
    {
        std::vector<uiin::Event> ev(1);
        ev[0].kind = uiin::EventKind::PointerMoved;
        ev[0].x = cx(resume); ev[0].y = cy(resume);
        ui.pushEvents(ev);
        rig.frames(2);
        CHECK(ui.wantsPointer(), "over the menu the pointer is the UI's (the game leaves the click)");
    }
    rig.click(cx(resume), cy(resume));
    rig.frame();
    CHECK(!rig.hud.paused && rig.hud.quit == 0, "a click on Resume closes the menu, and Quit is not pressed");
    {
        std::vector<uiin::Event> ev(1);
        ev[0].kind = uiin::EventKind::PointerMoved;
        ev[0].x = kW * 0.5f; ev[0].y = kH * 0.5f;
        ui.pushEvents(ev);
        rig.frames(2);
        CHECK(!ui.wantsPointer(), "over the crosshair, in play, the pointer is the game's");
    }

    // 4. A gamepad
    rig.nav(UiNav::Back);
    rig.frames(2);
    CHECK(rig.hud.paused && rig.hud.resume_focused, "Back opens the menu, on Resume");
    rig.nav(UiNav::Next);
    rig.frame();
    CHECK(rig.hud.quit_focused, "Next moves to Quit");
    rig.nav(UiNav::Previous);
    rig.frame();
    CHECK(rig.hud.resume_focused, "Previous moves back to Resume");
    rig.nav(UiNav::Back);
    rig.frame();
    CHECK(!rig.hud.paused, "Back closes it");
    rig.nav(UiNav::Back);
    rig.frame();
    rig.nav(UiNav::Next);
    rig.nav(UiNav::Accept);
    rig.frame();
    CHECK(rig.hud.quit == 1, "Back, Next, Accept: Quit is pressed with no keyboard and no mouse");

    // 5. The frame
    CHECK(ui.beginFrame(kW, kH, 1.0f) != nullptr, "a frame begins");
    CHECK(ui.beginFrame(kW, kH, 1.0f) == nullptr, "a second begin is refused while one is open");
    const uint64_t built = ui.framesBuilt();
    ui.frameDone();   // the game forgot engUiEndFrame
    CHECK(!ui.inFrame() && ui.framesBuilt() == built + 1, "the frame's end ends a frame left open");
    CHECK(!ui.endFrame(), "ending with none open is refused");

    // 6. Idle
    {
        GameUi idle(nullptr, nullptr, font.data(), font.size());
        Rig r{idle};
        r.hud.health = 75.0f;
        CHECK(idle.needsFrame(kW, kH, 1.0f), "before any frame, one is needed");
        r.settle();
        CHECK(!idle.needsFrame(kW, kH, 1.0f), "a still HUD needs no frame once built");
        const uint64_t before = idle.framesBuilt();
        const uint64_t shownBefore = idle.framesShown();
        using clock = std::chrono::steady_clock;
        const auto t0 = clock::now();
        int built = 0;
        for (int i = 0; i < 600; ++i) built += r.idleFrame() ? 1 : 0;
        const double idleUs = std::chrono::duration<double, std::micro>(clock::now() - t0).count() / 600.0;
        CHECK(built == 0 && idle.framesBuilt() == before,
              "600 idle frames: the HUD is built in none (%d)", built);
        CHECK(idle.framesShown() == shownBefore + 600, "and shown in all 600: the last frame built, again");
        const uint64_t b0 = idle.framesBuilt();
        const auto t1 = clock::now();
        r.frames(600);
        const double builtUs = std::chrono::duration<double, std::micro>(clock::now() - t1).count() / 600.0;
        std::printf("        an idle frame %.2f us, a built one %.2f us (%llu built)\n", idleUs, builtUs,
                    (unsigned long long)(idle.framesBuilt() - b0));
        // Measured 0.05 us against 1.07 (M4 Pro); a quarter leaves room for a
        // slow or sanitized machine without letting a rebuild hide.
        CHECK(idleUs * 4.0 < builtUs, "an idle frame costs under a quarter of a built one");
        r.settle();

        std::vector<uiin::Event> ev(1);
        ev[0].kind = uiin::EventKind::PointerMoved;
        ev[0].x = 20.0f; ev[0].y = 20.0f;
        idle.pushEvents(ev);
        CHECK(idle.needsFrame(kW, kH, 1.0f), "the pointer moving asks for a frame");
        r.settle();
        CHECK(idle.needsFrame(kW * 0.5f, kH, 1.0f), "a resize asks for a frame");
        CHECK(idle.needsFrame(kW, kH, 2.0f), "a new scale asks for a frame");
        CHECK(!idle.needsFrame(kW, kH, 1.0f), "and the size it was built at does not");
        idle.pushNav(UiNav::Back, true);
        CHECK(idle.needsFrame(kW, kH, 1.0f), "a gamepad's move asks for a frame");
        r.frame();
        idle.pushNav(UiNav::Back, false);
        r.settle();
        CHECK(r.hud.paused, "and the menu it opened is up, built by the frames asked for");
        CHECK(idle.beginFrame(kW, kH, 1.0f) && !idle.needsFrame(kW, kH, 1.0f),
              "inside an open frame no frame is needed");
        idle.endFrame();
    }

    if (g_failures) {
        std::printf("\ngame_ui_test: %d FAILURE(S)\n", g_failures);
        return 1;
    }
    std::printf("\ngame_ui_test: ALL PASS\n");
    return 0;
}
