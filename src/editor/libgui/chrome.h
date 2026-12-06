#pragma once
// ── The title bar the OS no longer draws, on libgui (WO-105) ────────────────
// The editor's window keeps its OS decorations but not their drawing
// (runtime/platform/title_bar.h): the menu bar sits where the title bar was.
// So the band must do what the title bar did: leave room for the window
// buttons on macOS, draw them where the OS removed them (Windows), move the
// window on a drag and zoom it on a double-click. The libgui front end of
// editor/window_chrome.h; every top-level page (the hub, the editor) uses it,
// so none of them loses the ability to move the window.
#include "runtime/platform/title_bar.h"

#include <libgui.hpp>

#include <algorithm>
#include <functional>
#include <string>

namespace edlg {

class TitleBar {
public:
    explicit TitleBar(void* nativeWindow) : m_window(nativeWindow) {}

    // The band's height (the OS's own title bar's), or 0 where the bar was
    // not hidden; and the space to leave on the leading edge for the buttons.
    float height() const { return platwin::titleBarHeight(m_window); }
    float inset() const { return platwin::titleBarInset(m_window); }

    // Empty band standing in for the title bar: drag moves the window,
    // double-click zooms it. Takes the width left on the row.
    void dragStrip(libgui::Ui& ui, const char* key) {
        using libgui::grow; using libgui::fixed; using libgui::Layout;
        const uint64_t id = libgui::id(key);
        ui.add_leaf(id, Layout::row().width(grow()).height(fixed(std::max(height(), 24.0f))), true,
                    [](LibguiPainter*, LibguiRect) {});
        const LibguiResponse r = libgui_interact(ui.raw(), id);
        m_strip = r.rect;
        // Zoom first: the second press of a double-click is also a drag's start.
        if (r.double_clicked) {
            platwin::toggleWindowZoom(m_window);
            m_moving = true;   // the rest of this press is not a drag
        } else if (r.active && !m_moving && (r.drag_delta.x != 0.0f || r.drag_delta.y != 0.0f)) {
            // The OS runs the move from here, once per gesture.
            platwin::beginWindowDrag(m_window);
            m_moving = true;
        }
        if (!r.active) m_moving = false;
    }

    // Minimise, maximise and close, drawn, where the OS removed its own
    // (Windows); nothing where it keeps them (macOS).
    void windowButtons(libgui::Ui& ui, const std::function<void()>& onClose) {
        if (!platwin::titleBarNeedsCustomButtons()) return;
        using libgui::fixed; using libgui::Layout;
        const float h = std::max(height(), 24.0f);
        for (int kind = 0; kind < 3; ++kind) {
            const uint64_t id = libgui::id(kind == 0 ? "win_min" : kind == 1 ? "win_max" : "win_close");
            // Hover and press as of the last frame: the leaf is painted from them.
            const bool hot = m_hot[kind], held = m_held[kind];
            ui.add_leaf(id, Layout::row().width(fixed(46.0f)).height(fixed(h)), true,
                        [kind, hot, held](LibguiPainter* p, LibguiRect r) {
                            // Close goes red, the others grey: every Windows window's convention.
                            if (hot) {
                                const LibguiColor bg = kind == 2 ? LibguiColor{0.77f, 0.17f, 0.11f, held ? 0.8f : 1.0f}
                                                                 : LibguiColor{1.0f, 1.0f, 1.0f, held ? 0.16f : 0.10f};
                                libgui_painter_rect(p, r, bg, 0.0f);
                            }
                            const LibguiColor fg{0.86f, 0.86f, 0.86f, 1.0f};
                            const float cx = r.x + r.w * 0.5f, cy = r.y + r.h * 0.5f, s = 5.0f;
                            if (kind == 0) libgui_painter_line(p, cx - s, cy, cx + s, cy, 1.0f, fg);
                            else if (kind == 1) {
                                libgui_painter_line(p, cx - s, cy - s, cx + s, cy - s, 1.0f, fg);
                                libgui_painter_line(p, cx + s, cy - s, cx + s, cy + s, 1.0f, fg);
                                libgui_painter_line(p, cx + s, cy + s, cx - s, cy + s, 1.0f, fg);
                                libgui_painter_line(p, cx - s, cy + s, cx - s, cy - s, 1.0f, fg);
                            } else {
                                libgui_painter_line(p, cx - s, cy - s, cx + s, cy + s, 1.0f, fg);
                                libgui_painter_line(p, cx + s, cy - s, cx - s, cy + s, 1.0f, fg);
                            }
                        });
            const LibguiResponse r = libgui_interact(ui.raw(), id);
            m_hot[kind] = r.hovered != 0;
            m_held[kind] = r.active != 0;
            if (r.clicked) {
                if (kind == 0) platwin::minimizeWindow(m_window);
                else if (kind == 1) platwin::toggleWindowZoom(m_window);
                else if (onClose) onClose();
            }
        }
    }

    // Where the drag strip was drawn last frame (the smoke drags by it).
    LibguiRect stripRect() const { return m_strip; }

private:
    void* m_window;
    bool m_moving = false;   // this press already moved or zoomed the window
    bool m_hot[3] = {}, m_held[3] = {};
    LibguiRect m_strip{};
};

}  // namespace edlg
