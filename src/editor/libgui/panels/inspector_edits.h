#pragma once
// ── InspectorEdits — libgui's widget signals onto the inspector's undo ──────
// The undo rule is the inspector model's (panels/inspector_panel/model.h):
// one continuous edit of a component is one undo step. ImGui says when an
// edit starts and ends (activated / deactivated); libgui reports `active`
// while a widget is dragged or typed in, so this follows the one widget an
// edit is in progress on:
//   - it starts on the first frame the widget is active, or changed while not
//     (an arrow key on a focused field: a step of its own);
//   - it ends on the first frame the widget is not active, or is not drawn
//     (the selection changed under it), with an undo step if anything changed.
// The "before" is taken before the widget's value is written into the
// component: every helper draws on a copy and writes it after the start, so
// a slider that jumps on the press still undoes to where it was.
//
// A component key of nullptr is the Transform, which takes the undo stack's
// lightweight path (inspect::TransformEdit).
#include "editor/panels/inspector_panel/model.h"

#include <libgui.hpp>

#include <cstring>
#include <string>
#include <type_traits>

namespace edlg {

class InspectorEdits {
public:
    // Around every frame the inspector draws.
    void beginFrame() { m_seen = false; }
    void endFrame(EngineContext& ctx) {
        if (m_widget && !m_seen) finish(ctx);
    }
    bool editing() const { return m_widget != 0; }

    // A continuous edit of `value`: `widget(T&)` draws on a copy and returns
    // libgui's response; `write(const T&)` puts a changed copy back.
    template <class T, class W, class Write>
    LibguiResponse edit(EngineContext& ctx, flecs::entity e, const char* compKey, const char* desc, const T& value,
                        W&& widget, Write&& write) {
        static_assert(std::is_trivially_copyable_v<T>);
        T v = value;
        const LibguiResponse r = widget(v);
        const bool changed = std::memcmp(&v, &value, sizeof(T)) != 0;
        start(ctx, e, r.id, r.active != 0, changed, compKey, desc);
        if (changed) write(v);
        settle(ctx, r.id, r.active != 0, changed);
        return r;
    }

    // A colour swatch with its picker (libgui_color_button): `rgba` holds
    // `n` floats (3 or 4), stored as the component stores them.
    bool color(libgui::Ui& ui, EngineContext& ctx, flecs::entity e, const char* key, float* rgba, int n,
               const char* compKey, const char* desc) {
        LibguiColor c{rgba[0], rgba[1], rgba[2], n == 4 ? rgba[3] : 1.0f};
        LibguiColorPickerOptions o{};
        libgui_color_picker_options_default(&o);
        o.alpha = n == 4 ? 1 : 0;
        const LibguiColorPickerResponse r = libgui_color_button(ui.raw(), key, &c, &o);
        const uint64_t id = libgui_id_from_name(key) ^ 0xC010u;
        const bool active = r.dragging && !r.finished;
        start(ctx, e, id, active, r.changed != 0, compKey, desc);
        if (r.changed) {
            rgba[0] = c.r; rgba[1] = c.g; rgba[2] = c.b;
            if (n == 4) rgba[3] = c.a;
        }
        settle(ctx, id, active, r.changed != 0);
        return r.changed != 0;
    }

    // A change that is one step at once (a checkbox, a combo, a button):
    // `widget(T&)` returns whether it changed the copy.
    template <class T, class W, class Write>
    bool step(EngineContext& ctx, flecs::entity e, const char* compKey, const char* desc, const T& value, W&& widget,
              Write&& write) {
        static_assert(std::is_trivially_copyable_v<T>);
        T v = value;
        widget(v);
        if (std::memcmp(&v, &value, sizeof(T)) == 0) return false;
        if (m_widget) finish(ctx);
        const nlohmann::json before = UndoStack::snapshotComponent(e, compKey);
        write(v);
        ctx.editor.undoStack.pushPropertyEdit(e, compKey, before, UndoStack::snapshotComponent(e, compKey), desc);
        ctx.editor.sceneDirty = true;
        return true;
    }

private:
    void start(EngineContext& ctx, flecs::entity e, uint64_t id, bool active, bool changed, const char* compKey,
               const char* desc) {
        if (m_widget == id || !(active || changed)) return;
        if (m_widget) finish(ctx);
        m_widget = id;
        m_changed = false;
        m_transform = compKey == nullptr;
        m_desc = desc;
        if (m_transform) m_tf.begin(e);
        else m_prop.begin(e, compKey);
    }
    void settle(EngineContext& ctx, uint64_t id, bool active, bool changed) {
        if (m_widget != id) return;
        m_seen = true;
        m_changed = m_changed || changed;
        if (!active) finish(ctx);
    }
    void finish(EngineContext& ctx) {
        if (m_transform) m_changed ? (void)m_tf.commit(ctx) : m_tf.cancel();
        else m_changed ? (void)m_prop.commit(ctx, m_desc.c_str()) : m_prop.cancel();
        m_widget = 0;
    }

    inspect::PropertyEdit m_prop;
    inspect::TransformEdit m_tf;
    uint64_t m_widget = 0;   // the widget an edit is in progress on
    bool m_seen = false, m_changed = false, m_transform = false;
    std::string m_desc;
};

}  // namespace edlg
