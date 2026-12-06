#pragma once
// ── The transform gizmo on libgui (WO-105) ───────────────────────────────────
// The Scene View as one leaf: the scene's texture with the gizmo painted over
// it with libgui's painter (lines and filled shapes), picked and dragged by
// core/transform_gizmo.h in the leaf's own points. The leaf's response is the
// view's (hover gates the fly camera, as the viewport widget's did). Above it,
// a row for the tool (Move, Rotate, Scale), the space and snapping; each
// button is the command its key runs.
//
// Snapping is the toggle, flipped while the platform's primary modifier (Cmd
// on a Mac, Ctrl elsewhere) is held during the drag.
#include "editor/core/editor_commands.h"
#include "editor/core/transform_gizmo.h"
#include "editor/editor_icons.h"

#include <libgui.hpp>

#include <cstring>
#include <string>
#include <functional>
#include <string_view>

namespace edlg {

class SceneGizmo {
public:
    // The tool row: icons, each named with its key on hover. run: the
    // editor's command runner; keys: the chords, for the names.
    void toolbar(libgui::Ui& ui, const GizmoState& g, bool playing, const shortcuts::ShortcutMap& keys,
                 const std::function<void(std::string_view)>& run) {
        using libgui::fit; using libgui::grow; using libgui::Frame; using libgui::Layout;
        auto _r = ui.container(libgui::id("gizmo_tools"),
                               Layout::row().width(grow()).height(fit()).padding(4.0f, 4.0f, 2.0f, 2.0f).gap(2.0f)
                                   .align(0, 1),
                               Frame::none());
        auto _e = ui.enabled(!playing);   // the play boundary
        auto button = [&](const char* key, const char* icon, bool on, const std::string& name) {
            // A selectable takes the width it is given: each its own.
            const float width = std::strlen(icon) > 4 ? 84.0f : 34.0f;   // an icon alone, or with a word
            auto _w = ui.container(libgui::id((std::string(key) + "_w").c_str()),
                                   Layout::row().width(libgui::fixed(width)).height(fit()), Frame::none());
            const LibguiResponse r = note(key, ui.selectable(libgui::id(key), icon, on));
            ui.tooltip(r.id, name.c_str());
            return r.clicked != 0;
        };
        auto tool = [&](const char* key, const char* icon, bool on, const char* id, const char* name) {
            const std::string chord = keys.spell(id);
            if (button(key, icon, on, chord.empty() ? std::string(name) : std::string(name) + "  " + chord)) run(id);
        };
        tool("gizmo_move", ICON_FA_ARROWS_UP_DOWN_LEFT_RIGHT, g.operation == GizmoOp::Translate, cmd::GizmoTranslate,
             "Move");
        tool("gizmo_rotate", ICON_FA_ROTATE, g.operation == GizmoOp::Rotate, cmd::GizmoRotate, "Rotate");
        tool("gizmo_scale", ICON_FA_UP_RIGHT_AND_DOWN_LEFT_FROM_CENTER, g.operation == GizmoOp::Scale,
             cmd::GizmoScale, "Scale");
        ui.space(10.0f);
        const bool world = g.mode == GizmoSpace::World;
        tool("gizmo_space", world ? ICON_FA_GLOBE " World" : ICON_FA_CUBE " Local", false, cmd::GizmoSpace,
             world ? "World space: the handles follow the world's axes" : "Local space: the handles follow the object's axes");
        if (button("gizmo_snap", ICON_FA_MAGNET, g.snap,
#if defined(__APPLE__)
                   "Snap (or hold Cmd while dragging)"
#else
                   "Snap (or hold Ctrl while dragging)"
#endif
                   ))
            m_toggleSnap = true;
    }
    // Snap's button is not a command (it has no key): the editor flips it here.
    bool takeSnapToggle() { const bool t = m_toggleSnap; m_toggleSnap = false; return t; }

    // The Scene View: the texture filling what it is given, the gizmo over
    // the selection. view/proj: the camera the texture was drawn with.
    LibguiResponse view(libgui::Ui& ui, uint64_t texture, EngineContext& ctx,
                        const float view[16], const float proj[16]) {
        using libgui::grow; using libgui::Layout;
        const uint64_t id = libgui::id("scene_view");
        // Painted when the frame ends, after the gizmo below has its shapes.
        ui.add_leaf(id, Layout::row().width(grow()).height(grow()), true,
                    [this, texture](LibguiPainter* p, LibguiRect r) {
                        libgui_painter_image(p, r, texture, 0.0f);
                        paint(p, r.x, r.y);
                    });
        const LibguiResponse r = libgui_interact(ui.raw(), id);
        m_rect = r.rect;
        m_drawn = false;
        tgz::Target target;
        if (!tgz::target(ctx, m_m.dragging(), target)) {
            m_m.end();
            return r;
        }
        GizmoState& g = ctx.gizmoState;
        tgz::View v;
        std::memcpy(v.view, view, sizeof v.view);
        std::memcpy(v.proj, proj, sizeof v.proj);
        v.w = r.rect.w;
        v.h = r.rect.h;
        tgz::Pointer p;
        // A pointer off the view is no hover, unless it is dragging a handle.
        const bool over = r.hovered || m_m.dragging();
        p.x = over ? r.mouse_pos.x - r.rect.x : -1.0e6f;
        p.y = over ? r.mouse_pos.y - r.rect.y : -1.0e6f;
        p.pressed = r.pressed != 0;
        p.down = r.active != 0;
#if defined(__APPLE__)
        const bool held = r.modifiers.logo != 0;
#else
        const bool held = r.modifiers.ctrl != 0;
#endif
        p.snap = g.snap != held;
        m_drawn = m_m.update(g, v, p);
        tgz::write(ctx, target, m_m.dragging());
        return r;
    }

    bool dragging() const { return m_m.dragging(); }
    // Over a handle: a press there is the gizmo's.
    bool overHandle() const { return m_m.hovered() != tgz::Handle::None || m_m.dragging(); }
    // Where a handle is grabbed, in the window's points (the smoke presses there).
    bool grabPoint(GizmoOp op, tgz::Handle h, float& x, float& y) const {
        if (!m_m.grabPoint(op, h, x, y)) return false;
        x += m_rect.x;
        y += m_rect.y;
        return true;
    }
    // Where a control of the tool row was drawn last frame, by its key.
    bool rect(std::string_view key, LibguiRect& out) const {
        for (const auto& [k, r] : m_rects)
            if (k == key) { out = r; return true; }
        return false;
    }

private:
    LibguiResponse note(const char* key, const LibguiResponse& r) {
        for (auto& [k, rr] : m_rects)
            if (k == key) { rr = r.rect; return r; }
        m_rects.push_back({key, r.rect});
        return r;
    }
    static LibguiColor colour(const tgz::Rgba& c) { return {c.r, c.g, c.b, c.a}; }

    void paint(LibguiPainter* p, float ox, float oy) const {
        if (!m_drawn) return;
        std::vector<float> xy;
        for (const tgz::Shape& s : m_m.shapes()) {
            xy.resize(s.xy.size());
            for (size_t i = 0; i + 1 < s.xy.size(); i += 2) { xy[i] = s.xy[i] + ox; xy[i + 1] = s.xy[i + 1] + oy; }
            const size_t n = xy.size() / 2;
            switch (s.kind) {
                case tgz::Shape::Line:
                    libgui_painter_line(p, xy[0], xy[1], xy[2], xy[3], s.width, colour(s.colour));
                    break;
                case tgz::Shape::Polyline:
                    if (n >= 2) libgui_painter_polyline(p, xy.data(), n, s.width, colour(s.colour));
                    break;
                case tgz::Shape::Fill:
                    if (n >= 3) libgui_painter_fill_polygon(p, xy.data(), n, colour(s.colour));
                    break;
            }
        }
    }

    tgz::Manipulator m_m;
    LibguiRect m_rect{};
    bool m_drawn = false, m_toggleSnap = false;
    std::vector<std::pair<std::string_view, LibguiRect>> m_rects;
};

}  // namespace edlg
