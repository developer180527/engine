#pragma once
// ── HierarchyView — the scene tree on libgui (WO-105) ───────────────────────
// The libgui front end of hier::HierarchyModel; the ImGui one is
// panels/hierarchy_panel.h. What the tree can do is the model's: listing,
// adding, deleting, reparenting with cycles refused, and applying structural
// changes after the walk. This file keeps which rows are collapsed and maps
// libgui's clicks, menus and drags onto the model. First written for the
// owner's sandbox (experiments/libgui_sandbox/hierarchy_view.cpp).
//
//   click             select
//   drag onto a row   make it the row's child (the model refuses a cycle)
//   drag below rows   back to the root
//   right-click row   Select, Unparent, Delete
//   right-click below the rows   the "+ Add" items
//   "+ Add"           the model's add items, as the ImGui menu
#include "editor/panels/hierarchy/model.h"

#include <libgui.hpp>

#include <cstring>
#include <map>
#include <set>
#include <string>

namespace edlg {

class HierarchyView {
public:
    static constexpr const char* kEntityDrag = "entity";

    void draw(libgui::Ui& ui, EngineContext& ctx) {
        using libgui::fit; using libgui::grow; using libgui::Frame; using libgui::Layout;
        m_rows.clear();
        auto _c = ui.container(libgui::id("hierarchy"),
                               Layout::column().width(grow()).height(grow()).padding(8.0f).gap(4.0f),
                               Frame::none().clip());
        {
            auto _r = ui.container(libgui::id("hier_toolbar"),
                                   Layout::row().width(grow()).height(fit()).gap(8.0f).align(0, 1), Frame::none());
            // A menu is a scope while open: its guard ends before the next widget.
            if (auto [open, _m] = ui.menu("+ Add"); open) addItems(ui, ctx);
            const std::string count = std::to_string(hier::entityCount(ctx.ecs)) + " entities";
            ui.label_muted(count.c_str());
        }
        ui.separator();
        {
            auto _s = ui.scroll_area("hier_scroll");
            hier::forEachRoot(ctx.ecs, [&](flecs::entity e) { drawNode(ui, ctx, e, 0); });
            // The space below the rows: a drop there unparents. Its own
            // container, so it is its own drop zone.
            auto _b = ui.container(libgui::id("hier_below"),
                                   Layout::column().width(grow()).height(grow()), Frame::none());
            LibguiDropZone z{};
            const char* kinds[] = {kEntityDrag};
            libgui_drop_zone(ui.raw(), kinds, 1, &z);
            if (z.dropped) m_model.requestReparent(ctx.ecs.entity(z.value), flecs::entity{});
            m_belowRect = z.rect;
            // The empty space's own menu: the "+ Add" items, as ImGui's.
            const uint64_t bg = libgui::id("hier_bg");
            ui.add_leaf(bg, Layout::column().width(grow()).height(grow()), true, [](LibguiPainter*, LibguiRect) {});
            if (auto [open, _m] = ui.context_menu(bg); open) addItems(ui, ctx);
        }
        // After every query has finished: structural changes are safe now.
        m_model.apply(ctx);
    }

    // The Delete command: the selection goes, now.
    void deleteSelected(EngineContext& ctx) {
        if (!ctx.editor.selected.is_alive()) return;
        m_model.requestDelete(ctx.editor.selected);
        m_model.apply(ctx);
    }

    // Where each row was drawn last frame, by entity id (the panel test
    // clicks and drags by these), and the space below the rows.
    const std::map<uint64_t, LibguiRect>& rowRects() const { return m_rows; }

    // The Entity menu's items (editor/core/editor_menus.h): what the + menu
    // and a row's menu do, from outside the panel. An unparent is applied on
    // the panel's next draw, like a drop.
    bool canAdd(const EngineContext& ctx, hier::AddKind k) const { return m_model.canAdd(ctx, k); }
    flecs::entity add(EngineContext& ctx, hier::AddKind k) { return m_model.add(ctx, k); }
    bool addRigidBodyToSelected(EngineContext& ctx) { return m_model.addRigidBodyToSelected(ctx); }
    bool unparent(flecs::entity e) { return m_model.requestUnparent(e); }
    LibguiRect belowRect() const { return m_belowRect; }

private:
    void addItems(libgui::Ui& ui, EngineContext& ctx) {
        // The same items, groups and enablement as the ImGui "+ Add" menu.
        const char* group = nullptr;
        for (const hier::AddItem& it : hier::addItems()) {
            if (group && std::strcmp(group, it.group) != 0) ui.menu_separator();
            group = it.group;
            auto _e = ui.enabled(m_model.canAdd(ctx, it.kind));
            if (ui.menu_item(it.label).clicked) m_model.add(ctx, it.kind);
        }
        ui.menu_separator();
        auto _e = ui.enabled(ctx.editor.selected.is_alive());
        if (ui.menu_item("RigidBody (add to selected)").clicked) m_model.addRigidBodyToSelected(ctx);
    }

    void drawNode(libgui::Ui& ui, EngineContext& ctx, flecs::entity e, uint64_t depth) {
        using libgui::fit; using libgui::grow; using libgui::Frame; using libgui::Layout;
        const bool kids = hier::hasChildren(e);
        const uint64_t key = e.id();
        const bool expanded = kids && !m_collapsed.count(key);
        const std::string label = hier::label(e);
        {
            // One container a row: the row's own drop zone.
            auto _r = ui.container(libgui_id_from_name(("hier_row:" + std::to_string(key)).c_str()),
                                   Layout::column().width(grow()).height(fit()), Frame::none());
            const LibguiTreeResponse r =
                ui.tree_row(key, depth, kids ? (expanded ? 2 : 1) : 0, label.c_str(), ctx.editor.selected == e);
            m_rows[key] = r.response.rect;
            if (r.toggled) {
                if (expanded) m_collapsed.insert(key); else m_collapsed.erase(key);
            } else if (r.response.clicked) {
                ctx.editor.selected = e;   // left click only: a right click opens the menu
            }
            libgui_drag_source(ui.raw(), r.response.id, kEntityDrag, key, label.c_str());
            LibguiDropZone z{};
            const char* kinds[] = {kEntityDrag};
            libgui_drop_zone(ui.raw(), kinds, 1, &z);
            if (z.dropped && z.value != key) m_model.requestReparent(ctx.ecs.entity(z.value), e);

            // The row's menu, scoped to this block: left open, the child rows
            // below would be built inside it.
            if (auto [open, _m] = ui.context_menu(r.response.id); open) {
                if (ui.menu_item("Select").clicked) ctx.editor.selected = e;
                if (!hier::isRoot(e) && ui.menu_item("Unparent").clicked) m_model.requestUnparent(e);
                ui.menu_separator();
                if (ui.menu_item("Delete").clicked) m_model.requestDelete(e);
            }
        }
        if (expanded) hier::forEachChild(e, [&](flecs::entity c) { drawNode(ui, ctx, c, depth + 1); });
    }

    hier::HierarchyModel m_model;
    std::set<uint64_t> m_collapsed;   // expanded by default, as a scene tree usually is
    std::map<uint64_t, LibguiRect> m_rows;
    LibguiRect m_belowRect{};
};

}  // namespace edlg
