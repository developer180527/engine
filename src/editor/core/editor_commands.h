#pragma once
// ── editor_commands — the editor's commands and their default chords ─────────
// One list for every editor front end. The ids are persisted in the user's
// shortcut overrides, so they are stable: rename a label freely, never an id.
#include "editor/core/shortcuts.h"

#include <string_view>

namespace cmd {

inline constexpr const char* Save        = "file.save";
inline constexpr const char* Quit        = "app.quit";
inline constexpr const char* Undo        = "edit.undo";
inline constexpr const char* Redo        = "edit.redo";
inline constexpr const char* Cut         = "edit.cut";
inline constexpr const char* Copy        = "edit.copy";
inline constexpr const char* Paste       = "edit.paste";
inline constexpr const char* Duplicate   = "edit.duplicate";
inline constexpr const char* Delete      = "edit.delete";
inline constexpr const char* SelectAll   = "edit.select_all";
inline constexpr const char* Settings    = "app.project_settings";
inline constexpr const char* PlayPause   = "play.toggle";
// Back to editing. Escape stops Play too, unless the game takes Escape for
// itself (a game that manages its own cursor: its pause menu).
inline constexpr const char* Stop        = "play.stop";
// Play with the player starting at the editor camera's eye, or at the
// selected entity (WO-126): the game reads where (engGetPlayStart).
inline constexpr const char* PlayFromHere      = "play.from_here";
inline constexpr const char* PlayFromSelection = "play.from_selection";
// Prefabs (WO-126): the selection's tree written as a prefab file and made an
// instance of it; the selected instance's edits written to its prefab, which
// every instance then has; the selected instance back to its prefab, keeping
// only its place and name. No default keys.
inline constexpr const char* CreatePrefab = "prefab.create";
inline constexpr const char* BakeNavigation = "nav.bake";   // WO-125
inline constexpr const char* ApplyPrefab  = "prefab.apply";
inline constexpr const char* RevertPrefab = "prefab.revert";
// The transform gizmo's tool and space (WO-105). Plain keys: a front end does
// not run them while a text field has the keyboard.
inline constexpr const char* GizmoTranslate = "gizmo.translate";
inline constexpr const char* GizmoRotate    = "gizmo.rotate";
inline constexpr const char* GizmoScale     = "gizmo.scale";
inline constexpr const char* GizmoSpace     = "gizmo.space";

inline bool isGizmoCommand(std::string_view id) {
    return id == GizmoTranslate || id == GizmoRotate || id == GizmoScale || id == GizmoSpace;
}

}  // namespace cmd

namespace shortcuts {

inline void defineEditorCommands(ShortcutMap& m) {
    using namespace shortcuts;
    auto on = [](uint8_t where, Key k, uint8_t mods = ModNone) { return Binding{where, Chord{k, mods}}; };

    m.define({cmd::Save,      "Save Scene",        {on(OnAll, Key::S, ModPrimary)}});
    m.define({cmd::Quit,      "Quit",              {on(OnAll, Key::Q, ModPrimary)}});
    m.define({cmd::Undo,      "Undo",              {on(OnAll, Key::Z, ModPrimary)}});
    // Where the platforms disagree rather than swap a key: Apple has one Redo,
    // Windows and Linux editors accept both.
    m.define({cmd::Redo,      "Redo",              {on(OnApple, Key::Z, ModPrimary | ModShift),
                                                    on(OnPc,    Key::Y, ModPrimary),
                                                    on(OnPc,    Key::Z, ModPrimary | ModShift)}});
    m.define({cmd::Cut,       "Cut",               {on(OnAll, Key::X, ModPrimary)}});
    m.define({cmd::Copy,      "Copy",              {on(OnAll, Key::C, ModPrimary)}});
    m.define({cmd::Paste,     "Paste",             {on(OnAll, Key::V, ModPrimary)}});
    m.define({cmd::Duplicate, "Duplicate",         {on(OnAll, Key::D, ModPrimary)}});
    // A Mac keyboard's "delete" key is Backspace by position; the forward
    // Delete key is missing from most of them.
    m.define({cmd::Delete,    "Delete",            {on(OnApple, Key::Backspace),
                                                    on(OnAll,   Key::Delete)}});
    m.define({cmd::SelectAll, "Select All",        {on(OnAll, Key::A, ModPrimary)}});
    m.define({cmd::Settings,  "Project Settings…", {on(OnAll, Key::Comma, ModPrimary)}});
    m.define({cmd::PlayPause, "Play / Pause",      {on(OnAll, Key::P, ModPrimary)}});
    m.define({cmd::Stop,      "Stop",              {on(OnAll, Key::P, ModPrimary | ModShift)}});
    m.define({cmd::PlayFromHere,      "Play from Here",      {}});
    m.define({cmd::PlayFromSelection, "Play from Selection", {}});
    m.define({cmd::CreatePrefab, "Create Prefab",     {}});
    m.define({cmd::ApplyPrefab,  "Apply to Prefab",   {}});
    m.define({cmd::RevertPrefab, "Revert to Prefab",  {}});
    m.define({cmd::BakeNavigation, "Bake Navigation", {}});
    m.define({cmd::GizmoTranslate, "Move Tool",    {on(OnAll, Key::T)}});
    m.define({cmd::GizmoRotate,    "Rotate Tool",  {on(OnAll, Key::R)}});
    m.define({cmd::GizmoScale,     "Scale Tool",   {on(OnAll, Key::Y)}});
    m.define({cmd::GizmoSpace,     "Toggle Local / World", {on(OnAll, Key::X)}});
}

}  // namespace shortcuts
