// scene_files_view.h — File's scene items on libgui (WO-105): New Scene and
// Save As ask for a name, Open Scene and Open Recent offer a list. The view
// only asks; EditorSession opens, makes and writes the files.
#pragma once
#include "editor/core/session.h"

#include <libgui.hpp>

#include <string>
#include <vector>

namespace edlg {

class SceneFilesView {
public:
    enum class Mode { None, Open, Recent, New, SaveAs };

    void show(Mode m, EditorSession& s) {
        m_mode = m;
        m_error.clear();
        m_name = m == Mode::SaveAs ? std::filesystem::path(s.sceneRel()).stem().string() + " copy"
               : m == Mode::New    ? std::string("New Scene") : std::string();
        m_list = m == Mode::Open ? s.sceneFiles() : m == Mode::Recent ? s.recentScenes() : std::vector<std::string>{};
    }
    bool open() const { return m_mode != Mode::None; }
    void close() { m_mode = Mode::None; }
    Mode mode() const { return m_mode; }
    const std::vector<std::string>& list() const { return m_list; }
    const std::string& error() const { return m_error; }

    // What a choice does, apart from drawing: the smoke and the tests call
    // these as a click would.
    bool choose(EditorSession& s, const std::string& rel) {
        if (!s.openScene(rel, m_error)) return false;
        m_mode = Mode::None;
        return true;
    }
    bool submit(EditorSession& s, const std::string& name) {
        m_name = name;
        const bool ok = m_mode == Mode::New ? s.newScene(name, m_error) : s.saveSceneAs(name, m_error);
        if (ok) m_mode = Mode::None;
        return ok;
    }

    // libgui has no modal: a scrim layer over the window, then the dialog's.
    void draw(libgui::Ui& ui, EditorSession& s, float windowW, float windowH) {
        using libgui::fit; using libgui::grow; using libgui::Frame; using libgui::Layout;
        if (m_mode == Mode::None) return;
        libgui_open_layer(ui.raw(), libgui::id("sf_scrim"), LIBGUI_LAYER_POPUP,
                          LibguiRect{0, 0, windowW, windowH}, Frame::none().fill({0.0f, 0.0f, 0.0f, 0.45f}));
        libgui_close_layer(ui.raw());

        const bool listing = m_mode == Mode::Open || m_mode == Mode::Recent;
        const float w = 440.0f, h = listing ? 360.0f : 200.0f;
        const LibguiRect rect{(windowW - w) * 0.5f, (windowH - h) * 0.5f, w, h};
        libgui_open_layer(ui.raw(), libgui::id("sf_dialog"), LIBGUI_LAYER_POPUP, rect,
                          Frame::none().fill({0.16f, 0.16f, 0.18f, 1.0f}).radius(8.0f).shadow());
        {
            auto _c = ui.container(libgui::id("sf_body"),
                                   Layout::column().width(grow()).height(grow()).padding(16.0f).gap(8.0f), Frame::none());
            ui.heading(m_mode == Mode::Open ? "Open Scene" : m_mode == Mode::Recent ? "Open Recent"
                       : m_mode == Mode::New ? "New Scene" : "Save Scene As");
            bool ok = false;
            if (listing) {
                const std::string open = s.sceneRel();
                if (m_list.empty())
                    ui.label_muted(m_mode == Mode::Recent ? "No scenes opened yet." : "The project has no scenes.");
                auto _l = ui.container(libgui::id("sf_list"), Layout::column().width(grow()).height(grow()).gap(2.0f),
                                       Frame::none());
                std::string picked;
                for (const std::string& rel : m_list) {
                    const std::string label = rel == open ? rel + "  (open)" : rel;
                    if (ui.selectable(label.c_str(), rel == open).clicked) picked = rel;
                }
                if (!picked.empty()) choose(s, picked);
            } else {
                ok = ui.text_input("sf_name", m_name, "Name").submitted;
                const std::string where = "Saved in assets/scenes, as " + m_name + ".scene";
                ui.label_muted(where.c_str());
            }
            if (!m_error.empty()) ui.label_muted(m_error.c_str());
            {
                auto _b = ui.container(libgui::id("sf_buttons"),
                                       Layout::row().width(grow()).height(fit()).gap(8.0f), Frame::none());
                if (!listing) ok |= ui.button(m_mode == Mode::New ? "Create" : "Save").clicked;
                if (ui.button("Cancel").clicked) m_mode = Mode::None;
            }
            if (ok && m_mode != Mode::None) submit(s, m_name);
        }
        libgui_close_layer(ui.raw());
    }

private:
    Mode m_mode = Mode::None;
    std::string m_name, m_error;
    std::vector<std::string> m_list;
};

}  // namespace edlg
