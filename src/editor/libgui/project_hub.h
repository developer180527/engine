#pragma once
// ── The project hub on libgui (WO-105) ──────────────────────────────────────
// The page shown before the editor when no project was named: the known
// projects (~/.engine/projects.json), a new one from a template (the same
// project::create as the engine_project CLI), or any folder by path. The
// libgui front end of editor/project_hub.h, item for item.
//
//   ProjectHubView: the page, drawn into any Ui (the panel test drives it
//                   headless); it says which project was picked.
//   runProjectHub:  the page's own loop on the editor's window, before the
//                   editor exists. Returns the project, or empty if the
//                   window was closed.
#include "editor/core/redraw.h"
#include "editor/editor_icons.h"
#include "editor/libgui/chrome.h"
#include "editor/libgui/editor_ui.h"
#include "editor/libgui/input.h"
#include "editor/libgui/ui_draw.h"
#include "project/known_projects.h"
#include "project/project_context.h"
#include "project/project_scaffold.h"
#include "runtime/runtime.h"

#include <libgui.hpp>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace edlg {

class ProjectHubView {
public:
    explicit ProjectHubView(void* nativeWindow = nullptr) : m_bar(nativeWindow) {
        m_projects = project::KnownProjects::load();
        // The user's home as every other editor file finds it: HOME has no
        // meaning on Windows, where this made ./Projects wherever the editor
        // was started (WO-157).
        m_location = (ProjectContext::homeDir() / "Projects").string();
    }

    // One frame of the page. The picked project's root, or empty.
    std::filesystem::path draw(libgui::Ui& ui) {
        using libgui::fit; using libgui::grow; using libgui::Frame; using libgui::Layout;
        std::filesystem::path picked;
        m_rects.clear();
        auto _c = ui.container(libgui::id("hub"), Layout::column().width(grow()).height(grow()).gap(6.0f), Frame::none());
        titleBand(ui);
        ui.separator();
        {
            auto _b = ui.container(libgui::id("hub_body"),
                                   Layout::column().width(grow()).height(grow()).padding(12.0f).gap(6.0f), Frame::none());
            if (m_creating) createForm(ui, picked);
            else projectList(ui, picked);
            if (!m_error.empty()) ui.label(m_error.c_str());
        }
        if (!picked.empty()) {
            const ProjectContext ctx = ProjectContext::load(picked);
            // A project it cannot read is refused when opened (WO-107): it is
            // not recorded, and certainly not under a default name.
            if (ctx.errors.empty()) project::KnownProjects::touch(ctx.name, picked);
        }
        return picked;
    }

    // The window's close (the drawn close button, where there is one).
    bool quit() const { return m_quit; }
    const std::string& error() const { return m_error; }
    // Where a control was drawn last frame, by its label (the panel test clicks by these).
    bool rect(const std::string& key, LibguiRect& out) const {
        const auto it = m_rects.find(key);
        if (it == m_rects.end()) return false;
        out = it->second;
        return true;
    }

private:
    LibguiResponse note(const std::string& key, const LibguiResponse& r) {
        m_rects[key] = r.rect;
        return r;
    }

    // The band where the title bar was: the page's name past the window
    // buttons, the drag strip, "New Project", and drawn buttons where needed.
    void titleBand(libgui::Ui& ui) {
        using libgui::fit; using libgui::grow; using libgui::fixed; using libgui::Frame; using libgui::Layout;
        const float band = std::max(m_bar.height(), 32.0f);
        auto _r = ui.container(libgui::id("hub_band"),
                               Layout::row().width(grow()).height(fixed(band)).padding(12.0f + m_bar.inset(), 8.0f, 0, 0)
                                   .gap(8.0f).align(0, 1),
                               Frame::none());
        ui.label(ICON_FA_CUBES "  Projects");
        m_bar.dragStrip(ui, "hub_drag");
        if (note("New Project", ui.button(m_creating ? "Back to list" : ICON_FA_PLUS "  New Project")).clicked) {
            m_creating = !m_creating;
            m_error.clear();
        }
        m_bar.windowButtons(ui, [this] { m_quit = true; });
    }

    void projectList(libgui::Ui& ui, std::filesystem::path& picked) {
        using libgui::fit; using libgui::grow; using libgui::fixed; using libgui::Frame; using libgui::Layout;
        {
            auto _l = ui.container(libgui::id("hub_list"), Layout::column().width(grow()).height(grow()).padding(6.0f),
                                   Frame::none().fill({0.072f, 0.072f, 0.072f, 1.0f}).border({1, 1, 1, 0.06f}, 1.0f)
                                       .radius(2.0f).clip());
            auto _s = ui.scroll_area("hub_list_scroll");
            if (m_projects.empty()) ui.label_muted("No projects yet: create one, or open a folder below.");
            for (int i = 0; i < (int)m_projects.size(); ++i) {
                const project::KnownProject& kp = m_projects[i];
                const bool missing = !kp.exists();
                const std::string label = kp.name + (missing ? "   (missing)" : "") + "      " + kp.path.string();
                const LibguiResponse r = note("project:" + kp.name, ui.selectable(
                    libgui::id(("hub_row:" + kp.path.string()).c_str()), label.c_str(), m_selected == i));
                if (r.clicked) m_selected = i;
                if (r.double_clicked && !missing) picked = kp.path;
            }
        }
        const bool have = m_selected >= 0 && m_selected < (int)m_projects.size();
        {
            auto _r = ui.container(libgui::id("hub_footer"), Layout::row().width(grow()).height(fit()).gap(8.0f).align(0, 1),
                                   Frame::none());
            {
                auto _e = ui.enabled(have && m_projects[m_selected].exists());
                if (note("Open", ui.button(ICON_FA_FOLDER_OPEN "  Open")).clicked && have) picked = m_projects[m_selected].path;
            }
            {
                auto _e = ui.enabled(have);
                if (ui.button("Remove from list").clicked && have) {
                    project::KnownProjects::remove(m_projects[m_selected].path);
                    m_projects = project::KnownProjects::load();
                    m_selected = -1;
                }
            }
        }
        {
            auto _r = ui.container(libgui::id("hub_open_path"), Layout::row().width(grow()).height(fit()).gap(8.0f).align(0, 1),
                                   Frame::none());
            {
                auto _f = ui.container(libgui::id("hub_path_field"), Layout::row().width(grow()).height(fit()), Frame::none());
                note("path", ui.text_input("hub_path", m_openPath, "path to an existing project...").response);
            }
            if (note("Open path", ui.button("Open path")).clicked) {
                const std::filesystem::path p = m_openPath;
                if (project::isProject(p)) { m_error.clear(); picked = p; }
                else m_error = "No project.json found at: " + p.string();
            }
        }
    }

    void createForm(libgui::Ui& ui, std::filesystem::path& picked) {
        using libgui::fit; using libgui::fixed; using libgui::grow; using libgui::Frame; using libgui::Layout;
        ui.heading("Create a new project");
        auto field = [&](const char* label, const char* key, std::string& value, const char* hint) {
            auto _r = ui.container(libgui::id(key), Layout::row().width(fixed(520.0f)).height(fit()).gap(8.0f).align(0, 1),
                                   Frame::none());
            {
                auto _l = ui.container(libgui::id((std::string(key) + "_l").c_str()),
                                       Layout::row().width(fixed(80.0f)).height(fit()), Frame::none());
                ui.label(label);
            }
            note(label, ui.text_input(key, value, hint).response);
        };
        field("Name", "hub_name", m_name, "MyGame");
        field("Location", "hub_location", m_location, "");
        const std::string folder =
            "Project folder: " + (std::filesystem::path(m_location) / (m_name.empty() ? "MyGame" : m_name)).string();
        ui.label_muted(folder.c_str());
        ui.space(6.0f);
        const auto& tpls = project::templates();
        for (int i = 0; i < (int)tpls.size(); ++i) {
            auto _r = ui.container(libgui::id(("hub_tpl:" + tpls[i].id).c_str()),
                                   Layout::row().width(grow()).height(fit()).gap(8.0f).align(0, 1), Frame::none());
            if (note("template:" + tpls[i].id, ui.selectable(libgui::id(("tpl:" + tpls[i].id).c_str()),
                                                              tpls[i].name.c_str(), m_template == i)).clicked)
                m_template = i;
            ui.label_muted(tpls[i].description.c_str());
        }
        ui.space(10.0f);
        auto _e = ui.enabled(!m_name.empty());
        if (note("Create", ui.button(ICON_FA_PLUS "  Create")).clicked && !m_name.empty()) {
            const std::filesystem::path dir = std::filesystem::path(m_location) / m_name;
            std::string err;
            if (project::create(dir, m_name, tpls[m_template].id, err)) {
                m_error.clear();
                picked = dir;
            } else {
                m_error = err;
            }
        }
    }

    TitleBar m_bar;
    std::vector<project::KnownProject> m_projects;
    int m_selected = -1, m_template = 0;
    bool m_creating = false, m_quit = false;
    std::string m_name, m_location, m_openPath, m_error;
    std::map<std::string, LibguiRect> m_rects;
};

// The hub's own loop on the runtime's window. It draws for a reason (input,
// libgui animating) and a moment after, as the editor does (edui::Redraw): a
// single frame drawn and then waited on never reaches the screen.
inline std::filesystem::path runProjectHub(EngineRuntime& rt) {
    IPlatform& platform = rt.platform();
    EditorUiDraw draw;
    std::string error;
    if (!draw.init(rt, error)) {
        LOG_ERROR("Editor", "the renderer: %s", error.c_str());
        return {};
    }
    std::vector<char> symbols;
    LibguiUi* raw = makeEditorUi(symbols, platform.keyboardConvention());
    if (!raw) return {};
    draw.prepareUi(raw);
    platform.enableUiInput(true);
    libgui::Ui& ui = *reinterpret_cast<libgui::Ui*>(&raw);   // a view, as LibguiEditor's

    ProjectHubView hub(platform.nativeWindowHandle());
    std::filesystem::path picked;
    std::vector<uiin::Event> events, keys;
    float dt = 0.0f;
    using Clock = std::chrono::steady_clock;
    const Clock::time_point t0 = Clock::now();
    auto now = [&] { return std::chrono::duration<double>(Clock::now() - t0).count(); };
    edui::Redraw redraw;
    redraw.request(now(), "start");
    double last = 0.0;
    while (picked.empty() && !hub.quit() && rt.frameBegin(dt)) {
        if (!rt.canPresent()) {   // unseen
            rt.frameEnd(false);
            platform.waitEvents(0.1);
            continue;
        }
        platform.takeUiEvents(events);
        if (!events.empty() || libgui_needs_frame(raw, (float)(now() - last))) redraw.request(now(), "input");
        if (!redraw.due(now())) {
            rt.frameEnd(false);
            platform.waitEvents(0.1);
            continue;
        }
        int ww = 0, wh = 0, fbw = 0, fbh = 0;
        platform.windowSize(ww, wh);
        platform.framebufferSize(fbw, fbh);
        if (ww <= 0 || wh <= 0 || fbw <= 0 || fbh <= 0) { rt.frameEnd(false); continue; }
        keys.clear();
        feed(ui, events, &keys);
        ui.begin_frame((float)ww, (float)wh, (float)fbw / (float)ww, dt);
        {
            using libgui::grow; using libgui::Frame; using libgui::Layout;
            auto _r = ui.container(libgui::id("root"), Layout::column().width(grow()).height(grow()), Frame::none());
            picked = hub.draw(ui);
        }
        ui.end_frame();
        if (ui.poisoned()) {
            LOG_ERROR("Editor", "libgui: %s", libgui_last_error());
            break;
        }
        applyOutput(ui, platform);
        draw.drawMain(raw);
        rt.frameEnd();
        redraw.drawn(now());
        last = now();
    }
    draw.releaseUi(raw);
    libgui_ui_free(raw);
    draw.shutdown();
    return picked;
}

}  // namespace edlg
