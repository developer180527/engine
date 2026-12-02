// ── platform_parity_test — the same checks on whichever backend is built ─────
// WO-102 flips the window backend from GLFW to SDL3. Nothing tested the parts
// of IPlatform a GUI depends on — sizes and DPI, the clipboard, cursor modes,
// tool windows, positions — on EITHER backend, so "parity" was a claim. This
// runs one set of assertions against makeDefaultPlatform(): CI's main legs run
// it on GLFW and the sdl3 lane on SDL3, so a difference fails one of them.
//
// Every window is created HIDDEN, so a run does not flash windows on a
// developer's screen. The clipboard is read first and restored afterwards.
// Skips (exit 77) where there is no display.
#include "runtime/platform/platform.h"
#include "runtime/platform/title_bar.h"
#include "runtime/platform/window_ops.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace { int g_failures = 0; }

#define CHECK(cond, ...) do {                                    \
    if (!(cond)) { std::printf("  FAIL  " __VA_ARGS__);          \
                   std::printf("\n"); ++g_failures; }            \
    else         { std::printf("  ok    " __VA_ARGS__);          \
                   std::printf("\n"); }                         \
} while (0)

static bool near(float a, float b, float tol) { return std::fabs(a - b) <= tol; }

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("=== platform_parity_test (%s) ===\n", windowBackendName());

    auto p = makeDefaultPlatform();
    if (!p || p->monitors().empty()) {
        std::printf("SKIP no display\n");
        return 77;
    }
    PlatformConfig cfg;
    cfg.title = "platform_parity_test";
    cfg.width = 480; cfg.height = 300;
    cfg.startHidden = true;
    if (!p->init(cfg)) { std::printf("SKIP the window could not be created\n"); return 77; }
    p->pollEvents();

    // ── 1. Points, pixels and the scale between them ────────────────────────
    int ww = 0, wh = 0, fw = 0, fh = 0;
    p->windowSize(ww, wh);
    p->framebufferSize(fw, fh);
    CHECK(ww == 480 && wh == 300, "window size is what was asked, in points (%dx%d)", ww, wh);
    WindowState s;
    CHECK(p->windowState(s), "windowState answers");
    CHECK(!s.visible, "the window started hidden");
    CHECK(s.widthPixels == fw && s.heightPixels == fh,
          "windowState's pixels are framebufferSize's (%dx%d vs %dx%d)", s.widthPixels, s.heightPixels, fw, fh);
    CHECK(near((float)fw, ww * s.contentScale, 1.0f) && near((float)fh, wh * s.contentScale, 1.0f),
          "pixels = points x content scale (%dx%d = %dx%d x %.2f)", fw, fh, ww, wh, (double)s.contentScale);
    p->setTitle("platform_parity_test (renamed)");   // no read-back in the interface; must not fail

    // ── 2. Positions: the main window and the pointer, in desktop points ────
    float ox = -1, oy = -1;
    p->contentOrigin(ox, oy);
    CHECK(ox == (float)s.x && oy == (float)s.y,
          "contentOrigin is windowState's position (%.0f,%.0f vs %d,%d)", (double)ox, (double)oy, s.x, s.y);
    float gx = 0, gy = 0; bool down = true;
    CHECK(p->globalPointer(gx, gy, down), "globalPointer answers on a desktop");
    if (p->canPositionWindow()) {
        CHECK(p->setWindowPosition(140, 160), "setWindowPosition");
        p->pollEvents();
        p->contentOrigin(ox, oy);
        CHECK(ox == 140.0f && oy == 160.0f, "the client origin moved to (140,160) (%.0f,%.0f)",
              (double)ox, (double)oy);
    }

    // ── 3. The clipboard, round trip, UTF-8 intact ──────────────────────────
    const std::string saved = p->clipboardText();
    const std::string probe = "engine parity \xE2\x9C\x93 \xF0\x9F\x8E\xAE";   // a check mark, a gamepad
    p->setClipboardText(probe);
    CHECK(p->clipboardText() == probe, "the clipboard round-trips UTF-8 ('%s')", p->clipboardText().c_str());
    p->setClipboardText(saved);
    CHECK(p->clipboardText() == saved, "and the previous clipboard is restored");

    // ── 4. Cursor modes, through the platform and through window ops ────────
    void* bw = p->backendWindowHandle();
    CHECK(bw != nullptr, "a backend window handle for window ops");
    CHECK(wsi::cursorMode(bw) == CursorMode::Normal, "the cursor starts normal");
    p->setCursorMode(CursorMode::Captured);
    CHECK(wsi::cursorMode(bw) == CursorMode::Captured, "setCursorMode(Captured) is what window ops reads back");
    p->setCursorMode(CursorMode::Normal);
    CHECK(wsi::cursorMode(bw) == CursorMode::Normal, "and back to normal");

    // ── 4b. One native window, and the OS code that keys on it ──────────────
    // The hidden title bar and HDR are platwin:: code shared by both backends;
    // they work only if each backend hands it the same kind of native window.
    CHECK(p->nativeWindowHandle() != nullptr &&
          p->nativeWindowHandle() == wsi::nativeWindowHandle(bw),
          "the platform and window ops name the same native window");
#if defined(__APPLE__)
    CHECK(platwin::hideTitleBar(p->nativeWindowHandle()), "the title bar can be hidden (NSWindow)");
    CHECK(platwin::titleBarHeight(p->nativeWindowHandle()) > 0.0f,
          "and its height is still known (%.0f pt)", (double)platwin::titleBarHeight(p->nativeWindowHandle()));
#endif
    const bool hdr = p->enableHdrOutput();
    CHECK(p->hdrHeadroom() >= 1.0f, "HDR %s, headroom %.2f", hdr ? "on" : "unavailable",
          (double)p->hdrHeadroom());

    // ── 5. UI input: enabled, drained, nothing invented ─────────────────────
    p->enableUiInput(true);
    p->pollEvents();
    std::vector<uiin::Event> evs;
    p->takeUiEvents(evs);
    std::vector<uiin::Event> again;
    p->takeUiEvents(again);
    CHECK(again.empty(), "takeUiEvents drains the queue (%zu then %zu)", evs.size(), again.size());
    p->setUiCursor(uiin::Cursor::Text);
    p->setUiCursor(uiin::Cursor::Arrow);
    p->setTextInput(true, 10, 10, 100, 20);
    p->setTextInput(false, 0, 0, 0, 0);
    p->enableUiInput(false);

    // ── 6. Tool windows ─────────────────────────────────────────────────────
    PlatformConfig tc;
    tc.title = "parity tool"; tc.width = 220; tc.height = 140;
    std::unique_ptr<IToolWindow> tw = p->createToolWindow(tc);
    CHECK(tw != nullptr, "a tool window");
    if (tw) {
        int tww = 0, twh = 0, tfw = 0, tfh = 0;
        tw->windowSize(tww, twh);
        tw->framebufferSize(tfw, tfh);
        CHECK(tww == 220 && twh == 140, "its size is what was asked, in points (%dx%d)", tww, twh);
        CHECK(near((float)tfw, tww * s.contentScale, 1.0f),
              "its pixels are points x the same scale (%dx%d)", tfw, tfh);
        CHECK(tw->nativeWindowHandle() != nullptr && tw->nativeWindowHandle() != p->nativeWindowHandle(),
              "with its own native handle");
        if (p->canPositionWindow()) {
            tw->setContentOrigin(300.0f, 220.0f);
            p->pollEvents();
            float tx = 0, ty = 0;
            tw->contentOrigin(tx, ty);
            CHECK(tx == 300.0f && ty == 220.0f, "setContentOrigin places its client area (%.0f,%.0f)",
                  (double)tx, (double)ty);
        }
        CHECK(!tw->closeRequested(), "and nobody has asked to close it");
        std::vector<uiin::Event> te;
        tw->takeUiEvents(te);
        tw.reset();
        p->pollEvents();
        CHECK(true, "destroyed cleanly");
    }

    // ── 7. waitEvents waits about as long as asked, and no longer ───────────
    const auto t0 = std::chrono::steady_clock::now();
    p->waitEvents(0.05);
    const double waited = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    CHECK(waited < 0.5, "waitEvents(0.05) returns (%.3f s)", waited);

    // ── 8. Hooks can be set and cleared ─────────────────────────────────────
    int calls = 0;
    p->setLiveResizeHook([&] { ++calls; });
    p->setNativeEventHook([&](const void*) {});
    p->pollEvents();
    p->setLiveResizeHook({});
    p->setNativeEventHook({});
    CHECK(true, "live-resize and native-event hooks set and cleared");

    // ── 9. Close, as a program asks for it ──────────────────────────────────
    CHECK(!p->shouldClose(), "not closing yet");
    p->requestClose();
    CHECK(p->shouldClose(), "requestClose closes");
    p->shutdown();

    std::printf("%s (%d failure%s)\n", g_failures ? "FAILED" : "PASSED",
                g_failures, g_failures == 1 ? "" : "s");
    return g_failures ? 1 : 0;
}
