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

inline constexpr const char* GizmoSnap      = "gizmo.snap";
// The menus' commands (the menu model, editor/core/editor_menus.h). Each is
// either built or shown with a WIP badge there; ids are stable either way.
inline constexpr const char* NewScene      = "file.new_scene";
inline constexpr const char* OpenScene     = "file.open_scene";
inline constexpr const char* OpenRecent    = "file.open_recent";
inline constexpr const char* SaveAs        = "file.save_as";
inline constexpr const char* ReloadScene   = "file.reload_scene";
inline constexpr const char* BuildGame     = "file.build_game";
inline constexpr const char* CloseProject  = "file.close_project";
inline constexpr const char* About         = "app.about";
inline constexpr const char* Preferences   = "app.preferences";
inline constexpr const char* Deselect      = "edit.deselect";
inline constexpr const char* Rename        = "edit.rename";
inline constexpr const char* CreateEmpty   = "entity.create.empty";
inline constexpr const char* CreateCamera  = "entity.create.camera";
inline constexpr const char* CreateCube    = "entity.create.cube";
inline constexpr const char* CreateSphere  = "entity.create.sphere";
inline constexpr const char* CreatePlane   = "entity.create.plane";
inline constexpr const char* CreateDirLight   = "entity.create.directional_light";
inline constexpr const char* CreatePointLight = "entity.create.point_light";
inline constexpr const char* AddRigidBody  = "entity.add_rigid_body";
inline constexpr const char* Unparent      = "entity.unparent";
inline constexpr const char* FrameSelected = "view.frame_selected";
inline constexpr const char* ShowGrid      = "view.show_grid";
inline constexpr const char* StepFrame     = "play.step";
inline constexpr const char* RecookAll     = "tools.recook_all";
inline constexpr const char* Profiler      = "tools.profiler";
inline constexpr const char* ResetLayout   = "window.reset_layout";
inline constexpr const char* HelpDocs      = "help.docs";
inline constexpr const char* HelpScripting = "help.scripting";
inline constexpr const char* HelpShortcuts = "help.shortcuts";
inline constexpr const char* ReportBug     = "help.report_bug";
// "window.tab:<tab id>": a panel, from the Window menu.
inline constexpr std::string_view WindowTabPrefix = "window.tab:";
// "tool.item:<index>": a kit's editor part's Tools item (eng_editor.h, WO-137).
inline constexpr std::string_view ToolItemPrefix = "tool.item:";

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
    m.define({cmd::GizmoSnap,      "Snap",                 {}});
    m.define({cmd::NewScene,     "New Scene",          {on(OnAll, Key::N, ModPrimary)}});
    m.define({cmd::OpenScene,    "Open Scene…",        {on(OnAll, Key::O, ModPrimary)}});
    m.define({cmd::OpenRecent,   "Open Recent",        {}});
    m.define({cmd::SaveAs,       "Save Scene As…",     {on(OnAll, Key::S, ModPrimary | ModShift)}});
    m.define({cmd::ReloadScene,  "Reload Scene",       {}});
    m.define({cmd::BuildGame,    "Build Game…",        {on(OnAll, Key::B, ModPrimary | ModShift)}});
    m.define({cmd::CloseProject, "Close Project",      {}});
    m.define({cmd::About,        "About",              {}});
    m.define({cmd::Preferences,  "Editor Preferences…", {}});
    m.define({cmd::Deselect,     "Deselect",           {}});
    m.define({cmd::Rename,       "Rename",             {on(OnPc, Key::F2)}});
    m.define({cmd::CreateEmpty,  "Empty",              {}});
    m.define({cmd::CreateCamera, "Camera",             {}});
    m.define({cmd::CreateCube,   "Cube",               {}});
    m.define({cmd::CreateSphere, "Sphere",             {}});
    m.define({cmd::CreatePlane,  "Plane",              {}});
    m.define({cmd::CreateDirLight,   "Directional Light", {}});
    m.define({cmd::CreatePointLight, "Point Light",       {}});
    m.define({cmd::AddRigidBody, "Add Rigid Body",     {}});
    m.define({cmd::Unparent,     "Unparent",           {}});
    // No default key yet: F is the sample game's Interact during Play.
    m.define({cmd::FrameSelected, "Frame Selected",    {}});
    m.define({cmd::ShowGrid,     "Grid",               {}});
    m.define({cmd::StepFrame,    "Step One Frame",     {}});
    m.define({cmd::RecookAll,    "Recook All Assets",  {}});
    m.define({cmd::Profiler,     "Profiler",           {}});
    m.define({cmd::ResetLayout,  "Reset Layout",       {}});
    m.define({cmd::HelpDocs,     "Documentation",      {}});
    m.define({cmd::HelpScripting, "Scripting API",     {}});
    m.define({cmd::HelpShortcuts, "Keyboard Shortcuts", {}});
    m.define({cmd::ReportBug,    "Report a Bug…",      {}});
}

}  // namespace shortcuts
