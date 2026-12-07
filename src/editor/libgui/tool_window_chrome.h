#pragma once
// ── A torn-off panel's title bar: its tab bar (WO-105) ───────────────────────
// A panel dragged out of the editor becomes an OS window. Its OS title bar
// would be a second title over the tab bar, and dragging it moves the window
// without the dock knowing, so the panel never docks back. So the OS title bar
// is hidden (runtime/platform/title_bar.h, the main window's way: the window
// stays an OS window, resizable and snapping) and the tab bar is the title:
//   - a tab dragged is libgui's: the only tab of a window moves the window and
//     docks it where it is dropped, one of several tears off
//   - the bar's empty part dragged moves the window (the OS runs the move),
//     and double-clicked zooms it, as a title bar does
//   - the window's buttons stay the OS's where it keeps them (macOS's traffic
//     lights, over the bar's left end, which the tabs leave clear: libgui's
//     bar insets); where hiding the title bar removed them (Windows), a close
//     at the bar's right end sends the window's tabs back to the main window
// Where the platform keeps its title bar (Linux, for now) none of this is
// drawn, and the tab still docks back when dragged.
#include "runtime/platform/title_bar.h"
#include "runtime/platform/ui_input.h"

#include <libgui.hpp>

#include <cmath>
#include <vector>

namespace edlg {

// The press on the bar's empty part, as a gesture: what the window should do.
// Pure, so the panel test drives it with events.
class BarGesture {
public:
    enum class Act { None, MoveWindow, Zoom };
    // A press this far from where it started (points) is a drag. Past
    // libgui's own tab threshold (6), so a tab's drag has begun by then and
    // says so through `dockDragging`.
    static constexpr float kDragDistance = 10.0f;
    static constexpr double kDoubleClick = 0.35;   // seconds between presses

    // `bar`: the bar's height; `barEnd`: where the bar's own part stops on
    // the right (the close button). `dockDragging`: libgui is dragging a tab.
    Act take(const std::vector<uiin::Event>& events, float bar, float barEnd, bool dockDragging, double now) {
        Act act = Act::None;
        for (const uiin::Event& e : events) {
            if (e.kind == uiin::EventKind::PointerButton && e.button == uiin::PointerButton::Primary) {
                if (e.pressed) {
                    const bool onBar = e.y >= 0.0f && e.y < bar && e.x >= 0.0f && e.x < barEnd;
                    if (onBar && m_lastPress >= 0.0 && now - m_lastPress < kDoubleClick &&
                        std::hypot(e.x - m_x, e.y - m_y) < kDragDistance) {
                        act = Act::Zoom;
                        m_pressed = false;
                        m_lastPress = -1.0;
                        continue;
                    }
                    m_pressed = onBar;
                    m_x = e.x; m_y = e.y;
                    m_lastPress = onBar ? now : -1.0;
                } else {
                    m_pressed = false;
                }
            } else if (e.kind == uiin::EventKind::PointerMoved && m_pressed) {
                if (std::hypot(e.x - m_x, e.y - m_y) >= kDragDistance) {
                    m_pressed = false;
                    m_lastPress = -1.0;
                    // A tab's drag is the dock's: it moves the window itself.
                    if (!dockDragging) act = Act::MoveWindow;
                }
            } else if (e.kind == uiin::EventKind::FocusLost || e.kind == uiin::EventKind::PointerLeft) {
                m_pressed = false;
            }
        }
        return act;
    }

private:
    bool m_pressed = false;
    float m_x = 0.0f, m_y = 0.0f;
    double m_lastPress = -1.0;
};

class ToolWindowChrome {
public:
    // The tab bar's height: the editor theme's tab_height (theme.h).
    static constexpr float kBar = 28.0f;

    // After creating the window: hide its title bar. False where the platform
    // keeps it (then nothing else here is done).
    bool adopt(void* nativeWindow) {
        m_window = nativeWindow;
        m_on = platwin::hideTitleBar(nativeWindow);
        m_close = m_on && platwin::titleBarNeedsCustomButtons();
        return m_on;
    }
    bool on() const { return m_on; }
    // The room the tab bar leaves at its ends: the OS's buttons at the left
    // (measured: they move with the system's settings), the close at the right.
    float leading() const { return m_on ? platwin::titleBarInset(m_window) : 0.0f; }
    float trailing() const { return m_close ? kBar : 0.0f; }

    // Each frame, after the dock is drawn into the window's frame (`width`
    // points wide): the close button over the bar's right end. True when it
    // was clicked.
    bool closeButton(libgui::Ui& ui) {
        if (!m_close) return false;
        const uint64_t id = libgui::id("tool_close");
        const LibguiRect at{m_width - kBar, 0.0f, kBar, kBar};
        libgui_open_layer(ui.raw(), libgui::id("tool_close_layer"), 1, at, libgui::Frame::none());
        const bool hot = m_hot, held = m_held;
        ui.add_leaf(id, libgui::Layout::row().width(libgui::grow()).height(libgui::grow()), true,
                    [hot, held](LibguiPainter* p, LibguiRect r) {
                        if (hot) libgui_painter_rect(p, r, LibguiColor{0.77f, 0.17f, 0.11f, held ? 0.8f : 1.0f}, 0.0f);
                        const LibguiColor fg{0.86f, 0.86f, 0.86f, 1.0f};
                        const float cx = r.x + r.w * 0.5f, cy = r.y + r.h * 0.5f, s = 4.5f;
                        libgui_painter_line(p, cx - s, cy - s, cx + s, cy + s, 1.0f, fg);
                        libgui_painter_line(p, cx + s, cy - s, cx - s, cy + s, 1.0f, fg);
                    });
        const LibguiResponse r = libgui_interact(ui.raw(), id);
        libgui_close_layer(ui.raw());
        m_hot = r.hovered;
        m_held = r.active;
        return r.clicked != 0;
    }

    // The window's events this frame, before it is drawn: a drag on the bar's
    // empty part moves the window, a double-click zooms it.
    void takeEvents(const std::vector<uiin::Event>& events, float width, bool dockDragging, double now) {
        m_width = width;
        if (!m_on) return;
        switch (m_bar.take(events, kBar, width - trailing(), dockDragging, now)) {
        case BarGesture::Act::MoveWindow: platwin::beginWindowDrag(m_window); break;
        case BarGesture::Act::Zoom: platwin::toggleWindowZoom(m_window); break;
        case BarGesture::Act::None: break;
        }
    }

private:
    void* m_window = nullptr;
    bool m_on = false, m_close = false;
    float m_width = 0.0f;
    bool m_hot = false, m_held = false;
    BarGesture m_bar;
};

}  // namespace edlg
