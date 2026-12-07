#pragma once
// ── A plugin's own window on libgui (WO-105) ────────────────────────────────
// The libgui editor's drawPluginWindows: one dock tab per plugin opened from
// the Plug-in Manager, with its status lines and then the plugin's own
// controls, which it draws from onEditorUI() through the engineUi* facade
// (engine/engine_api.h). The facade's five widgets go to libgui here, as the
// ImGui editor sends them to ImGui (imgui_bgfx.cpp): a kit's panel draws
// unchanged in either editor, and never links a UI toolkit.
//
// The facade is C with no Ui argument, so the Ui a plugin draws into is the
// one a PluginBodyScope names, for as long as it lives. Outside one (a plugin
// calling engineUi* from anywhere but its onEditorUI) every widget does
// nothing and answers false, as with no backend.
#include "editor/libgui/panels/tool_views.h"
#include "editor/panels/plugins/model.h"
#include "runtime/plugin.h"

#include <engine/engine_api.h>
#include <libgui.hpp>

#include <string>
#include <unordered_map>

namespace edlg {

namespace pluginui {
inline libgui::Ui*& current() { static libgui::Ui* ui = nullptr; return ui; }
// The widget each label last drew, for a test to find it (libgui_rect_of), as
// the panels keep their rows' rects: the facade answers only true or false.
inline std::unordered_map<std::string, uint64_t>& ids() { static std::unordered_map<std::string, uint64_t> m; return m; }
inline bool note(const char* label, const LibguiResponse& r) { ids()[label] = r.id; return true; }

// Registered once by the libgui editor; the facade routes here from then on.
inline void installBackend() {
    static const EngineUiBackend backend = {
        [](const char* s) { if (libgui::Ui* u = current()) u->label(s); },
        [](const char* l) {
            libgui::Ui* u = current();
            if (!u) return false;
            const LibguiResponse r = u->button(l);
            return note(l, r) && r.clicked != 0;
        },
        [](const char* l, float* v, float lo, float hi) {
            libgui::Ui* u = current();
            if (!u) return false;
            const float was = *v;
            note(l, u->slider(l, *v, lo, hi));
            return *v != was;
        },
        [](const char* l, bool* v) {
            libgui::Ui* u = current();
            if (!u) return false;
            const bool was = *v;
            note(l, u->checkbox(l, *v));
            return *v != was;
        },
        []() { if (libgui::Ui* u = current()) u->separator(); },
    };
    engineUiSetBackend(&backend);
}
}  // namespace pluginui

// The facade draws into `ui` while this lives.
class PluginBodyScope {
public:
    explicit PluginBodyScope(libgui::Ui& ui) : m_was(pluginui::current()) { pluginui::current() = &ui; }
    ~PluginBodyScope() { pluginui::current() = m_was; }
    PluginBodyScope(const PluginBodyScope&) = delete;
    PluginBodyScope& operator=(const PluginBodyScope&) = delete;
private:
    libgui::Ui* m_was;
};

// One plugin's window: `plugin` null when it is no longer attached (a kit
// unloaded, or a layout naming one this project does not have).
inline void drawPluginWindow(libgui::Ui& ui, const std::string& name, IEnginePlugin* plugin, bool simulating) {
    auto _c = ui.container(libgui::id(("plugin:" + name).c_str()), tv::col(), libgui::Frame::none().clip());
    auto _s = ui.scroll_area(("plugin_scroll:" + name).c_str());
    if (!plugin) {
        ui.label_muted((name + " is not attached. It comes back when it is (a kit, at its next load).").c_str());
        return;
    }
    const auto details = pluginsview::pluginDetails(plugin, simulating);
    for (size_t i = 0; i < details.size(); ++i) {
        if (i == 1 && simulating) {
            tv::spanRow(ui, libgui::id(("plugin_state:" + name).c_str()), {{details[i], pluginsview::kGreen}});
            continue;
        }
        ui.label_muted(details[i].c_str());
    }
    ui.separator();
    PluginBodyScope scope(ui);
    plugin->onEditorUI();   // its own controls, through engineUi*, or nothing
}

}  // namespace edlg
