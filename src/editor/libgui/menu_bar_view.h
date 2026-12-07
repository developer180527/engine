#pragma once
// ── The editor's menus, drawn in its own top strip (Windows, Linux) ──────────
// The same menus the Mac shows in its menu bar (editor/core/editor_menus.h).
// A working item is libgui's own menu row; a WIP one is greyed, with a small
// "WIP" pill where the shortcut column starts, and does nothing when clicked.
#include "editor/editor_icons.h"
#include "runtime/platform/native_menu.h"

#include <libgui.hpp>

#include <string>
#include <vector>

namespace edlg {

namespace menubar {

// The badge: a small rounded pill, the accent's colour at low strength.
inline void wipBadge(libgui::Ui& ui, uint64_t key) {
    ui.add_leaf(key, libgui::Layout::row().width(libgui::fixed(32.0f)).height(libgui::fixed(15.0f)), false,
                [](LibguiPainter* p, LibguiRect r) {
                    libgui_painter_rect_bordered(p, r, LibguiColor{0.231f, 0.490f, 0.800f, 0.16f}, 7.5f, 1.0f,
                                                 LibguiColor{0.231f, 0.490f, 0.800f, 0.55f});
                    libgui_painter_text_centered(p, r, 10.0f, LibguiColor{0.58f, 0.72f, 0.90f, 1.0f}, "WIP");
                });
}

// A WIP row: as tall as a menu row, its text greyed, the pill, and the
// shortcut the item will have. Built of real widgets so its width counts
// toward the menu's (a leaf of its own could not measure its text).
inline void wipRow(libgui::Ui& ui, const platwin::MenuItem& it) {
    using libgui::fixed; using libgui::grow; using libgui::Layout;
    const std::string key = "menu_wip:" + it.command;
    // The row's padding is libgui's menu row's: item padding 6, gutter 9.
    auto _r = ui.container(libgui::id(key.c_str()),
                           Layout::row().width(grow()).height(fixed(24.0f)).padding(15.0f, 6.0f, 0.0f, 0.0f)
                               .gap(10.0f).align(0, 1),
                           libgui::Frame::none());
    {
        auto _e = ui.enabled(false);
        ui.label(it.label.c_str());
    }
    ui.add_leaf(libgui::id((key + ":gap").c_str()), Layout::row().width(grow()).height(fixed(1.0f)), false,
                [](LibguiPainter*, LibguiRect) {});
    wipBadge(ui, libgui::id((key + ":badge").c_str()));
    if (!it.hint.empty()) {
        auto _e = ui.enabled(false);
        ui.label(it.hint.c_str());
    }
}

}  // namespace menubar

// Draws the menus as the strip's leading items. Returns the command of the
// item chosen this frame, or "".
inline std::string drawMenus(libgui::Ui& ui, const std::vector<platwin::Menu>& menus) {
    std::string chosen;
    for (const platwin::Menu& m : menus) {
        auto [open, _m] = ui.menu(m.title.c_str());
        if (!open) continue;
        for (const platwin::MenuItem& it : m.items) {
            if (it.separator) { ui.menu_separator(); continue; }
            if (it.role != platwin::MenuRole::Command) continue;   // the Mac's own items
            if (!it.working) { menubar::wipRow(ui, it); continue; }
            const std::string label = it.checked ? ICON_FA_CHECK "  " + it.label : it.label;
            if (libgui_menu_item_ex(ui.raw(), label.c_str(), it.hint.c_str(), it.enabled ? 1 : 0).clicked)
                chosen = it.command;
        }
    }
    return chosen;
}

}  // namespace edlg
