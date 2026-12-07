#pragma once
// ── AssetBrowserView — the project's files on libgui (WO-105) ───────────────
// The libgui front end of ab::AssetBrowserModel; the ImGui one is
// panels/asset_browser/panel.h. Everything the browser knows and does is the
// model's (listing, selection by path, open, create, rename, duplicate,
// delete); this file lays it out and keeps widget state: which folders are
// open in the tree, the modal being shown and its text. First written for the
// owner's sandbox (experiments/libgui_sandbox/asset_browser_view.cpp).
//
// A file row is a drag source of kind "asset" (kAssetDrag): the Inspector's
// Script and Animation slots take it, as they take the ImGui editor's
// ASSET_PATH payload. A drag carries a number, not a string, so the value is
// the path's id and paths() turns it back (asset_drag.h).
//
// draw() returns what opening an entry resolved to, for the editor to carry
// out: spawning needs the scene and the loader, viewing text needs a tab.
#include "editor/libgui/panels/asset_drag.h"
#include "editor/panels/asset_browser/model.h"

#include <libgui.hpp>

#include <cstdio>
#include <filesystem>
#include <map>
#include <set>
#include <string>

namespace edlg {

class AssetBrowserView {
public:
    // What the view needs from the engine each frame.
    struct Env {
        ab::SpawnableFn spawnable;   // which files spawn into the scene (a model the mesh cooker takes)
        assetlib::AssetRegistry* registry = nullptr;
        std::filesystem::path projectRoot, assetsRoot;
        CookService* cook = nullptr;
        std::function<bool(const std::string&)> isLoaded;
        float windowW = 0, windowH = 0;   // the modal's scrim covers this
    };

    ab::OpenRequest draw(libgui::Ui& ui, const Env& env) {
        using libgui::fixed; using libgui::grow; using libgui::Frame; using libgui::Layout;
        ab::OpenRequest out;
        m_rows.clear();
        m_model.syncRoot(env.assetsRoot);
        m_model.update(env.spawnable, env.registry, env.projectRoot, env.isLoaded);

        auto _c = ui.container(libgui::id("asset_browser"),
                               Layout::column().width(grow()).height(grow()).padding(8.0f).gap(6.0f),
                               Frame::none().clip());
        toolbar(ui, env);
        ui.separator();
        {
            auto _b = ui.container(libgui::id("ab_body"), Layout::row().width(grow()).height(grow()).gap(8.0f),
                                   Frame::none());
            {
                auto _t = ui.container(libgui::id("ab_tree"),
                                       Layout::column().width(fixed(170.0f)).height(grow()).padding(6.0f), pane());
                auto _s = ui.scroll_area("ab_tree_scroll");
                m_expanded.insert(m_model.root().string());   // the root starts open, as in ImGui
                tree(ui, m_model.root(), 0);
            }
            {
                auto _l = ui.container(libgui::id("ab_list"),
                                       Layout::column().width(grow()).height(grow()).padding(6.0f).gap(2.0f), pane());
                auto _s = ui.scroll_area("ab_list_scroll");
                files(ui, env, out);
                background(ui, env);
            }
            {
                auto _d = ui.container(libgui::id("ab_detail"),
                                       Layout::column().width(fixed(220.0f)).height(grow()).padding(10.0f).gap(4.0f),
                                       pane());
                detail(ui, out);
            }
        }
        if (!m_status.empty()) ui.label_muted(m_status.c_str());
        modal(ui, env);
        return out;
    }

    // A one-line status under the panes ("spawned x", "cannot spawn: ...").
    void setStatus(std::string s) { m_status = std::move(s); }

    // The paths of the rows dragged from here (for the drop's receiver).
    const AssetPaths& paths() const { return m_paths; }
    // Where each file's row was drawn last frame, by file name (the panel
    // test clicks and drags by these).
    const std::map<std::string, LibguiRect>& rowRects() const { return m_rows; }
    // The space below the files (its right-click menu makes files).
    LibguiRect backgroundRect() const { return m_bgRect; }

private:
    enum class Modal { None, Create, Rename, Delete };

    static LibguiColor toLibgui(ab::Rgba c) { return {c.r / 255.0f, c.g / 255.0f, c.b / 255.0f, c.a / 255.0f}; }
    // The ImGui editor's child windows: WindowBg with a 6%-white hairline.
    static LibguiFrame pane() {
        return libgui::Frame::none().fill({0.072f, 0.072f, 0.072f, 1.0f}).border({1.0f, 1.0f, 1.0f, 0.06f}, 1.0f)
            .radius(2.0f).clip();
    }
    // A small filled square: a registry-state badge or a file-type swatch.
    static void swatch(libgui::Ui& ui, const std::string& key, LibguiColor c, float size, float radius) {
        ui.add_leaf(libgui::id(key.c_str()),
                    libgui::Layout::row().width(libgui::fixed(size)).height(libgui::fixed(size)), false,
                    [c, radius](LibguiPainter* p, LibguiRect r) { libgui_painter_rect(p, r, c, radius); });
    }

    void toolbar(libgui::Ui& ui, const Env& env) {
        using libgui::fit; using libgui::fixed; using libgui::grow; using libgui::Frame; using libgui::Layout;
        auto _r = ui.container(libgui::id("ab_toolbar"), Layout::row().width(grow()).height(fit()).gap(6.0f).align(0, 1),
                               Frame::none());
        ui.label_muted(m_model.breadcrumb().c_str());
        ui.add_leaf(libgui::id("ab_toolbar_gap"), Layout::row().width(grow()).height(fixed(1.0f)), false,
                    [](LibguiPainter*, LibguiRect) {});
        // The ImGui panel has these on the empty-area menu: the same model calls.
        if (ui.button("New Folder").clicked) {
            m_newKind = ab::NewKind::Folder; m_name = "New Folder"; m_modal = Modal::Create;
        }
        if (ui.button("New Script").clicked) {
            m_newKind = ab::NewKind::ScriptLua; m_name = "NewScript"; m_modal = Modal::Create;
        }
        if (ui.button("Refresh").clicked) {
            m_model.clearSelection();
            m_model.requestRefresh(env.cook);
        }
        if (ui.button(m_model.viewMode() == ab::ViewMode::Grid ? "Grid" : "List").clicked) m_model.toggleViewMode();
    }

    void tree(libgui::Ui& ui, const std::filesystem::path& dir, uint64_t depth) {
        const auto subs = ab::listSubdirs(dir);
        const std::string p = dir.string();
        const bool expanded = m_expanded.count(p) != 0;
        const uint64_t branch = subs.empty() ? 0 : (expanded ? 2 : 1);
        const std::string label = dir == m_model.root() ? "assets" : dir.filename().string();
        const LibguiTreeResponse r =
            ui.tree_row(libgui::id(p.c_str()), depth, branch, label.c_str(), dir == m_model.currentDir());
        if (r.toggled) {
            if (expanded) m_expanded.erase(p); else m_expanded.insert(p);
        } else if (r.response.clicked) {
            m_model.navigate(dir);
        }
        if (expanded)
            for (const auto& s : subs) tree(ui, s, depth + 1);
    }

    void files(libgui::Ui& ui, const Env& env, ab::OpenRequest& out) {
        using libgui::fit; using libgui::grow; using libgui::Frame; using libgui::Layout;
        const auto& list = m_model.files();
        if (list.empty()) { ui.label_muted("(empty)"); return; }
        // "Grid" is a denser list for now: the tile grid comes with thumbnails.
        const bool dense = m_model.viewMode() == ab::ViewMode::Grid;
        for (int i = 0; i < (int)list.size(); ++i) {
            const ab::FileEntry& f = list[i];
            auto _r = ui.container(libgui::id(("row:" + f.fullPath).c_str()),
                                   Layout::row().width(grow()).height(fit()).gap(6.0f).align(0, 1), Frame::none());
            const ab::IconStyle sty = ab::iconStyle(f.ext, f.isDir);
            swatch(ui, "type:" + f.fullPath, toLibgui(sty.bg), dense ? 10.0f : 14.0f, 3.0f);

            std::string label = f.name;
            if (!f.isDir) label += "   " + ab::formatSize(f.sizeBytes);
            if (f.loaded) label += "   (loaded)";
            const LibguiResponse r =
                ui.selectable(libgui::id(f.fullPath.c_str()), label.c_str(), m_model.selectedIndex() == i);
            m_rows[f.name] = r.rect;
            if (!f.isDir) libgui_drag_source(ui.raw(), r.id, kAssetDrag, m_paths.add(f.fullPath), f.name.c_str());

            if (!f.isDir && f.reg.found)
                swatch(ui, "state:" + f.fullPath, toLibgui(ab::stateColor(f.reg.state)), 8.0f, 4.0f);

            if (r.clicked) m_model.select(i);
            if (r.double_clicked) out = m_model.open(f);
            if (r.secondary_pressed) { m_model.select(i); m_model.setActionTarget(f); }

            // The same model calls as panel.h's item menu.
            if (auto [open, _m] = ui.context_menu(r.id); open) {
                if (ui.menu_item("Open").clicked) out = m_model.openActionTarget();
                if (ui.menu_item("Rename").clicked) {
                    m_name = std::filesystem::path(m_model.actionTarget()).filename().string();
                    m_modal = Modal::Rename;
                }
                if (!m_model.actionTargetIsDir() && ui.menu_item("Duplicate").clicked) m_model.duplicateTarget(env.cook);
                if (ab::canReveal() && ui.menu_item(ab::revealLabel()).clicked)
                    ab::revealInFileManager(m_model.actionTarget());
                ui.menu_separator();
                if (ui.menu_item("Delete").clicked) m_modal = Modal::Delete;
            }
        }
    }

    // The space below the files: right-click for the folder's own menu, the
    // same model calls as panel.h's empty-area menu.
    void background(libgui::Ui& ui, const Env& env) {
        const uint64_t bg = libgui::id("ab_list_bg");
        ui.add_leaf(bg, libgui::Layout::column().width(libgui::grow()).height(libgui::grow()), true,
                    [](LibguiPainter*, LibguiRect) {});
        m_bgRect = ui.interact(bg).rect;
        auto [open, _m] = ui.context_menu(bg);
        if (!open) return;
        auto create = [&](ab::NewKind k, const char* name) { m_newKind = k; m_name = name; m_modal = Modal::Create; };
        if (ui.menu_item("New Folder").clicked) create(ab::NewKind::Folder, "New Folder");
        if (ui.menu_item("New Lua Script").clicked) create(ab::NewKind::ScriptLua, "NewScript");
        if (ui.menu_item("New Python Script").clicked) create(ab::NewKind::ScriptPython, "NewScript");
        if (ui.menu_item("New C++ Script").clicked) create(ab::NewKind::ScriptCpp, "NewScript");
        ui.menu_separator();
        if (ab::canReveal() && ui.menu_item(ab::revealLabel()).clicked) ab::revealInFileManager(m_model.currentDir());
        if (ui.menu_item("Refresh").clicked) {
            m_model.clearSelection();
            m_model.requestRefresh(env.cook);
        }
    }

    void detail(libgui::Ui& ui, ab::OpenRequest& out) {
        const ab::FileEntry* sel = m_model.selected();
        if (!sel) { ui.label_muted("Select a file to see details"); return; }
        ui.heading(sel->name.c_str());
        if (sel->isDir) { ui.label_muted("Folder: double-click to open"); return; }
        ui.separator();
        auto line = [&](const char* k, const std::string& v) {
            const std::string s = std::string(k) + "   " + v;
            ui.label(s.c_str());
        };
        line("Size", ab::formatSize(sel->sizeBytes));
        if (sel->reg.found) {
            line("UUID", sel->reg.uuid.substr(0, 14) + "...");
            line("State", ab::stateName(sel->reg.state));
            line("Cook v", std::to_string(sel->reg.cookVersion));
            if (sel->reg.cookedBytes > 0) {
                line("Cooked", ab::formatSize(sel->reg.cookedBytes));
                if (sel->sizeBytes > 0) {
                    char pct[32];
                    std::snprintf(pct, sizeof pct, "%.0f%% of source",
                                  (double)sel->reg.cookedBytes / (double)sel->sizeBytes * 100.0);
                    line("Ratio", pct);
                }
            }
            if (sel->reg.cookedAt > 0) line("Cooked at", ab::formatTime(sel->reg.cookedAt));
        } else {
            ui.label_muted(sel->supported ? "Not in registry" : "Not cookable");
        }
        ui.space(8.0f);
        {
            auto _e = ui.enabled(sel->supported);
            if (ui.button("Load & Spawn").clicked && sel->supported) out = m_model.open(*sel);
        }
        if (ab::isViewableText(sel->ext) && ui.button("View").clicked) out = m_model.open(*sel);
    }

    // libgui has no modal: a scrim layer over the window, then the dialog's.
    void modal(libgui::Ui& ui, const Env& env) {
        using libgui::fit; using libgui::grow; using libgui::Frame; using libgui::Layout;
        if (m_modal == Modal::None) return;
        libgui_open_layer(ui.raw(), libgui::id("ab_scrim"), LIBGUI_LAYER_POPUP,
                          LibguiRect{0, 0, env.windowW, env.windowH}, Frame::none().fill({0.0f, 0.0f, 0.0f, 0.45f}));
        libgui_close_layer(ui.raw());

        const float w = 380.0f, h = 190.0f;
        const LibguiRect rect{(env.windowW - w) * 0.5f, (env.windowH - h) * 0.5f, w, h};
        libgui_open_layer(ui.raw(), libgui::id("ab_dialog"), LIBGUI_LAYER_POPUP, rect,
                          Frame::none().fill({0.16f, 0.16f, 0.18f, 1.0f}).radius(8.0f).shadow());
        {
            auto _c = ui.container(libgui::id("ab_dialog_body"),
                                   Layout::column().width(grow()).height(grow()).padding(16.0f).gap(8.0f), Frame::none());
            bool ok = false, cancel = false;
            if (m_modal == Modal::Delete) {
                const std::string q =
                    "Delete \"" + std::filesystem::path(m_model.actionTarget()).filename().string() + "\"?";
                ui.heading(q.c_str());
                ui.label_muted("This cannot be undone.");
            } else {
                ui.heading(m_modal == Modal::Rename ? "Rename"
                           : m_newKind == ab::NewKind::Folder ? "New folder" : "New script");
                if (m_modal == Modal::Create && m_newKind != ab::NewKind::Folder) {
                    static const char* kLangs[] = {"Lua", "Python", "C++"};
                    libgui_combo(ui.raw(), "Language", &m_scriptLang, kLangs, 3);
                    m_newKind = m_scriptLang == 0 ? ab::NewKind::ScriptLua
                              : m_scriptLang == 1 ? ab::NewKind::ScriptPython : ab::NewKind::ScriptCpp;
                }
                ok = ui.text_input("ab_name", m_name, "Name").submitted;
            }
            {
                auto _b = ui.container(libgui::id("ab_dialog_buttons"),
                                       Layout::row().width(grow()).height(fit()).gap(8.0f), Frame::none());
                const char* verb = m_modal == Modal::Delete ? "Delete" : m_modal == Modal::Rename ? "Rename" : "Create";
                ok |= ui.button(verb).clicked;
                cancel = ui.button("Cancel").clicked;
            }
            if (ok) {
                switch (m_modal) {
                case Modal::Create: m_model.createInCurrentDir(m_newKind, m_name, env.cook); break;
                case Modal::Rename: m_model.renameTarget(m_name, env.cook); break;
                case Modal::Delete: m_model.deleteTarget(env.cook); break;
                case Modal::None: break;
                }
                // An empty name is refused by the model; the dialog stays open.
                if (m_modal == Modal::Delete || !m_name.empty()) m_modal = Modal::None;
            }
            if (cancel) m_modal = Modal::None;
        }
        libgui_close_layer(ui.raw());
    }

    ab::AssetBrowserModel m_model;
    AssetPaths m_paths;
    std::map<std::string, LibguiRect> m_rows;
    LibguiRect m_bgRect{};
    std::set<std::string> m_expanded;   // folder paths open in the tree
    Modal m_modal = Modal::None;
    ab::NewKind m_newKind = ab::NewKind::Folder;
    uint64_t m_scriptLang = 0;          // 0 Lua, 1 Python, 2 C++
    std::string m_name, m_status;
};

}  // namespace edlg
