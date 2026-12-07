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
#include <cmath>
#include <functional>
#include <string>
#include <vector>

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
        m_regions.insert(m_regions.end(), {r.rect.x, r.rect.y, r.rect.w, r.rect.h});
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

    // Minimise, maximise and close, drawn where the OS removed its own
    // (Windows, Linux); nothing where it keeps them (macOS). Drawn as Chrome
    // and Windows 11 draw theirs: 46-point cells flush with each other and
    // the window's top-right corner, the full band's height, thin glyphs;
    // close goes red with a white glyph, the others a faint highlight; and
    // maximise becomes restore (two squares) while the window is maximised.
    // Also hands the band's empty stretches to the platform (Linux moves the
    // window from them), so call it once per band, after its drag strips.
    void windowButtons(libgui::Ui& ui, const std::function<void()>& onClose) {
        // The empty stretches recorded this frame, as {x, y, w, h}.
        platwin::setTitleBarDragRegions(m_window, m_regions.data(), (int)(m_regions.size() / 4));
        m_regions.clear();
        if (!platwin::titleBarNeedsCustomButtons()) return;
        using libgui::fit; using libgui::fixed; using libgui::Layout;
        const float h = std::max(height(), 32.0f);
        const bool zoomed = platwin::isWindowZoomed(m_window);
        auto _c = ui.container(libgui::id("win_buttons"), Layout::row().width(fit()).height(fixed(h)).gap(0.0f),
                               libgui::Frame::none());
        for (int kind = 0; kind < 3; ++kind) {
            const uint64_t id = libgui::id(kind == 0 ? "win_min" : kind == 1 ? "win_max" : "win_close");
            // Hover and press as of the last frame: the leaf is painted from them.
            const bool hot = m_hot[kind], held = m_held[kind];
            ui.add_leaf(id, Layout::row().width(fixed(46.0f)).height(fixed(h)), true,
                        [kind, hot, held, zoomed](LibguiPainter* p, LibguiRect r) { paintButton(p, r, kind, hot, held, zoomed); });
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
    static void paintButton(LibguiPainter* p, LibguiRect r, int kind, bool hot, bool held, bool zoomed) {
        if (hot) {
            const LibguiColor bg = kind == 2 ? LibguiColor{0.769f, 0.169f, 0.110f, held ? 0.85f : 1.0f}   // #C42B1C
                                             : LibguiColor{1.0f, 1.0f, 1.0f, held ? 0.14f : 0.08f};
            libgui_painter_rect(p, r, bg, 0.0f);
        }
        const LibguiColor fg = (hot && kind == 2) ? LibguiColor{1, 1, 1, 1} : LibguiColor{0.86f, 0.86f, 0.86f, 1.0f};
        // A 10-point glyph on whole points, so its 1-point lines stay sharp.
        const float cx = std::floor(r.x + r.w * 0.5f) + 0.5f, cy = std::floor(r.y + r.h * 0.5f) + 0.5f, s = 5.0f;
        auto box = [&](float x0, float y0, float x1, float y1) {
            libgui_painter_line(p, x0, y0, x1, y0, 1.0f, fg);
            libgui_painter_line(p, x1, y0, x1, y1, 1.0f, fg);
            libgui_painter_line(p, x1, y1, x0, y1, 1.0f, fg);
            libgui_painter_line(p, x0, y1, x0, y0, 1.0f, fg);
        };
        if (kind == 0) {
            libgui_painter_line(p, cx - s, cy, cx + s, cy, 1.0f, fg);
        } else if (kind == 1 && !zoomed) {
            box(cx - s, cy - s, cx + s, cy + s);
        } else if (kind == 1) {
            // Restore: a square in front, the corner of one behind it.
            box(cx - s, cy - s + 2.0f, cx + s - 2.0f, cy + s);
            libgui_painter_line(p, cx - s + 2.0f, cy - s + 2.0f, cx - s + 2.0f, cy - s, 1.0f, fg);
            libgui_painter_line(p, cx - s + 2.0f, cy - s, cx + s, cy - s, 1.0f, fg);
            libgui_painter_line(p, cx + s, cy - s, cx + s, cy + s - 2.0f, 1.0f, fg);
            libgui_painter_line(p, cx + s, cy + s - 2.0f, cx + s - 2.0f, cy + s - 2.0f, 1.0f, fg);
        } else {
            libgui_painter_line(p, cx - s, cy - s, cx + s, cy + s, 1.0f, fg);
            libgui_painter_line(p, cx + s, cy - s, cx - s, cy + s, 1.0f, fg);
        }
    }

    void* m_window;
    std::vector<float> m_regions;   // this frame's drag strips, {x, y, w, h} each
    bool m_moving = false;   // this press already moved or zoomed the window
    bool m_hot[3] = {}, m_held[3] = {};
    LibguiRect m_strip{};
};

}  // namespace edlg
