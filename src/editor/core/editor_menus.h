#pragma once
// ── editor_menus — the editor's menus, as data ───────────────────────────────
// One list, drawn two ways: in the Mac's menu bar (runtime/platform/
// native_menu.h, NSMenu) and in the editor's own top strip everywhere else.
// The front end fills a MenuState from the editor each time a menu opens and
// runs the chosen item's command id through its usual command path.
//
// The menus are a serious engine's full set. Not every item is built yet: an
// item whose command is not in builtCommand() is shown with a "WIP" badge and
// never runs (owner's decision, 2026-12-07: the whole menu now, each item
// built in its own time). Building one = handling its id in the front end's
// runMenuCommand and adding it to builtCommand(); the menu then shows it as
// a normal item.
//
// Layout follows each platform's convention: on Apple an app menu holds
// About, Settings and Quit, and the Window menu has Minimize / Zoom / Full
// Screen; elsewhere Quit ends File, Project Settings ends Edit, About is in
// Help.
#include "editor/core/editor_commands.h"
#include "runtime/platform/native_menu.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace edmenu {

struct Panel {
    std::string id;      // the tab's id, as the front end names it
    std::string title;
    bool        open = false;   // already shown somewhere: the item is ticked
};

// What the menus depend on, read from the editor as a menu opens.
struct MenuState {
    bool apple = false;           // the Mac's layout (app menu, ⌘ keys)
    bool canUndo = false, canRedo = false;
    std::string undoWhat, redoWhat;   // "Move Entity", or empty
    bool editing = true;          // not playing and not paused
    bool paused = false;
    bool hasSelection = false;
    bool selectionIsRoot = true;
    bool selectionInPrefab = false;   // part of a prefab instance (PrefabPart)
    bool prefabInstance = false;      // the selection is an instance's root
    bool primitivesReady = false;     // Cube / Sphere / Plane have meshes
    bool building = false;            // engine_build is running
    bool canPaste = false;            // Copy or Cut holds a tree, and editing
    // The transform gizmo (editor/gizmo_state.h's, without its flecs).
    enum class Tool : uint8_t { Move, Rotate, Scale };
    Tool tool = Tool::Move;
    bool localSpace = true;
    bool snap = false;
    std::vector<Panel> panels;
    std::vector<std::string> toolItems;   // kits' editor parts' Tools items, in order (eng_editor.h)
};

// Commands the editor runs today; anything else in the menus is WIP.
inline bool builtCommand(std::string_view id) {
    static constexpr std::string_view kBuilt[] = {
        cmd::Save, cmd::Quit, cmd::Undo, cmd::Redo, cmd::Duplicate, cmd::Delete,
        cmd::Settings, cmd::PlayPause, cmd::Stop, cmd::PlayFromHere, cmd::PlayFromSelection,
        cmd::CreatePrefab, cmd::ApplyPrefab, cmd::RevertPrefab, cmd::BakeNavigation,
        cmd::GizmoTranslate, cmd::GizmoRotate, cmd::GizmoScale, cmd::GizmoSpace, cmd::GizmoSnap,
        cmd::ReloadScene, cmd::BuildGame, cmd::Deselect,
        cmd::CreateEmpty, cmd::CreateCamera, cmd::CreateCube, cmd::CreateSphere, cmd::CreatePlane,
        cmd::CreateDirLight, cmd::CreatePointLight, cmd::AddRigidBody, cmd::Unparent,
        cmd::ResetLayout, cmd::Cut, cmd::Copy, cmd::Paste, cmd::Rename, cmd::StepFrame,
        cmd::FrameSelected, cmd::Profiler, cmd::HelpShortcuts,
        cmd::NewScene, cmd::OpenScene, cmd::OpenRecent, cmd::SaveAs, cmd::CloseProject,
    };
    if (id.substr(0, cmd::WindowTabPrefix.size()) == cmd::WindowTabPrefix) return true;
    if (id.substr(0, cmd::ToolItemPrefix.size()) == cmd::ToolItemPrefix) return true;
    for (std::string_view b : kBuilt)
        if (b == id) return true;
    return false;
}

// A chord as the Mac's menu shows it: a key equivalent and its modifiers.
inline void nativeKey(const shortcuts::Chord& c, bool apple, char32_t& key, uint8_t& mods) {
    key = 0;
    mods = 0;
    if (!c.valid()) return;
    const int k = (int)c.key;
    if (k >= (int)Key::A && k <= (int)Key::Z) key = (char32_t)('a' + (k - (int)Key::A));
    else if (k >= (int)Key::Num0 && k <= (int)Key::Num9) key = (char32_t)('0' + (k - (int)Key::Num0));
    else if (k >= (int)Key::F1 && k <= (int)Key::F12) key = platwin::kMenuKeyF1 + (char32_t)(k - (int)Key::F1);
    else switch (c.key) {
        case Key::Comma: key = ','; break;
        case Key::Period: key = '.'; break;
        case Key::Slash: key = '/'; break;
        case Key::Minus: key = '-'; break;
        case Key::Equal: key = '='; break;
        case Key::Semicolon: key = ';'; break;
        case Key::Apostrophe: key = '\''; break;
        case Key::LeftBracket: key = '['; break;
        case Key::RightBracket: key = ']'; break;
        case Key::Backslash: key = '\\'; break;
        case Key::GraveAccent: key = '`'; break;
        case Key::Space: key = ' '; break;
        case Key::Backspace: key = platwin::kMenuKeyBackspace; break;
        case Key::Delete: key = platwin::kMenuKeyDelete; break;
        case Key::Enter: key = platwin::kMenuKeyReturn; break;
        case Key::Escape: key = platwin::kMenuKeyEscape; break;
        default: return;   // not a key a menu can show
    }
    using namespace shortcuts;
    if (c.mods & ModPrimary)   mods |= apple ? platwin::MenuKeyCommand : platwin::MenuKeyControl;
    if (c.mods & ModSecondary) mods |= apple ? platwin::MenuKeyControl : platwin::MenuKeyCommand;
    if (c.mods & ModShift)     mods |= platwin::MenuKeyShift;
    if (c.mods & ModAlt)       mods |= platwin::MenuKeyOption;
}

// The menus, for this state.
inline std::vector<platwin::Menu> editorMenus(const MenuState& s, const shortcuts::ShortcutMap& keys) {
    using platwin::Menu;
    using platwin::MenuItem;
    using platwin::MenuRole;
    std::vector<Menu> out;

    // An item for a command: its label from the shortcut map unless given,
    // its chord spelled and as a key equivalent, WIP unless built.
    auto item = [&](std::string_view id, bool enabled = true, std::string label = {}) {
        MenuItem m;
        m.command = std::string(id);
        if (label.empty()) {
            for (const auto& c : keys.commands())
                if (c.id == id) { label = c.label; break; }
        }
        m.label = label.empty() ? std::string(id) : label;
        m.hint = keys.spell(id);
        const std::vector<shortcuts::Chord> chords = keys.chords(id);
        if (!chords.empty()) nativeKey(chords.front(), s.apple, m.key, m.keyMods);
        m.working = builtCommand(id);
        m.enabled = enabled;
        return m;
    };
    auto native = [](const char* label, MenuRole role, char32_t key = 0, uint8_t mods = 0) {
        MenuItem m;
        m.label = label;
        m.role = role;
        m.key = key;
        m.keyMods = mods;
        return m;
    };
    auto checked = [](MenuItem m, bool on) { m.checked = on; return m; };
    const MenuItem rule = MenuItem::rule();
    const bool editable = s.hasSelection && s.editing;

    if (s.apple) {
        out.push_back({"Engine", {
            item(cmd::About, true, "About Engine"),
            rule,
            item(cmd::Settings, true, "Project Settings…"),
            item(cmd::Preferences),
            rule,
            native("Hide Engine", MenuRole::Hide, 'h', platwin::MenuKeyCommand),
            native("Hide Others", MenuRole::HideOthers, 'h', platwin::MenuKeyCommand | platwin::MenuKeyOption),
            native("Show All", MenuRole::ShowAll),
            rule,
            item(cmd::Quit, true, "Quit Engine"),
        }, Menu::Kind::App});
    }

    {
        Menu file{"File", {}, Menu::Kind::Plain};
        file.items = {
            item(cmd::NewScene, s.editing),
            item(cmd::OpenScene, s.editing),
            item(cmd::OpenRecent, s.editing),
            rule,
            item(cmd::Save, true, "Save Scene"),
            item(cmd::SaveAs, true),
            item(cmd::ReloadScene, s.editing),
            rule,
            item(cmd::BuildGame, true, s.building ? "Build Game…  (building)" : "Build Game…"),
            rule,
            item(cmd::CloseProject),
        };
        if (!s.apple) {
            file.items.push_back(rule);
            file.items.push_back(item(cmd::Quit, true, "Exit"));
        }
        out.push_back(std::move(file));
    }

    {
        Menu edit{"Edit", {}, Menu::Kind::Plain};
        edit.items = {
            item(cmd::Undo, s.canUndo, s.undoWhat.empty() ? "Undo" : "Undo " + s.undoWhat),
            item(cmd::Redo, s.canRedo, s.redoWhat.empty() ? "Redo" : "Redo " + s.redoWhat),
            rule,
            item(cmd::Cut, editable),
            item(cmd::Copy, s.hasSelection),
            item(cmd::Paste, s.canPaste),
            item(cmd::Duplicate, editable),
            item(cmd::Delete, editable),
            rule,
            item(cmd::SelectAll, s.editing),
            item(cmd::Deselect, s.hasSelection),
            item(cmd::Rename, editable),
        };
        if (!s.apple) {
            edit.items.push_back(rule);
            edit.items.push_back(item(cmd::Settings, true, "Project Settings…"));
            edit.items.push_back(item(cmd::Preferences));
        }
        out.push_back(std::move(edit));
    }

    out.push_back({"Entity", {
        item(cmd::CreateEmpty, s.editing, "Create Empty"),
        item(cmd::CreateCamera, s.editing, "Create Camera"),
        rule,
        item(cmd::CreateCube, s.editing && s.primitivesReady, "Cube"),
        item(cmd::CreateSphere, s.editing && s.primitivesReady, "Sphere"),
        item(cmd::CreatePlane, s.editing && s.primitivesReady, "Plane"),
        rule,
        item(cmd::CreateDirLight, s.editing, "Directional Light"),
        item(cmd::CreatePointLight, s.editing, "Point Light"),
        rule,
        item(cmd::AddRigidBody, editable),
        item(cmd::Unparent, editable && !s.selectionIsRoot),
        rule,
        item(cmd::CreatePrefab, editable && !s.selectionInPrefab),
        item(cmd::ApplyPrefab, editable && s.prefabInstance),
        item(cmd::RevertPrefab, editable && s.prefabInstance),
    }, Menu::Kind::Plain});

    out.push_back({"View", {
        item(cmd::FrameSelected, s.hasSelection),
        rule,
        checked(item(cmd::GizmoTranslate), s.tool == MenuState::Tool::Move),
        checked(item(cmd::GizmoRotate), s.tool == MenuState::Tool::Rotate),
        checked(item(cmd::GizmoScale), s.tool == MenuState::Tool::Scale),
        item(cmd::GizmoSpace, true, s.localSpace ? "Use World Space" : "Use Local Space"),
        checked(item(cmd::GizmoSnap, true, "Snap to Grid"), s.snap),
        rule,
        item(cmd::ShowGrid, true, "Show Grid"),
    }, Menu::Kind::Plain});

    out.push_back({"Play", {
        item(cmd::PlayPause, true, s.editing ? "Play" : s.paused ? "Resume" : "Pause"),
        item(cmd::Stop, !s.editing),
        item(cmd::StepFrame, s.paused),
        rule,
        item(cmd::PlayFromHere, s.editing),
        item(cmd::PlayFromSelection, s.editing && s.hasSelection),
    }, Menu::Kind::Plain});

    {
        Menu tools{"Tools", {
            item(cmd::BakeNavigation, s.editing),
            item(cmd::RecookAll),
            rule,
            item(cmd::Profiler),
        }, Menu::Kind::Plain};
        // Kits' editor parts, below the editor's own.
        if (!s.toolItems.empty()) tools.items.push_back(rule);
        for (size_t i = 0; i < s.toolItems.size(); ++i)
            tools.items.push_back(item(std::string(cmd::ToolItemPrefix) + std::to_string(i), true, s.toolItems[i]));
        out.push_back(std::move(tools));
    }

    {
        Menu window{"Window", {}, s.apple ? Menu::Kind::Window : Menu::Kind::Plain};
        if (s.apple) {
            window.items = {
                native("Minimize", MenuRole::Minimize, 'm', platwin::MenuKeyCommand),
                native("Zoom", MenuRole::Zoom),
                native("Enter Full Screen", MenuRole::FullScreen, 'f',
                       platwin::MenuKeyCommand | platwin::MenuKeyControl),
                rule,
            };
        }
        for (const Panel& p : s.panels) {
            // A shown panel is ticked and not offered again: the dock has no
            // close button yet, so adding it twice would show it twice.
            MenuItem m = item(std::string(cmd::WindowTabPrefix) + p.id, !p.open, p.title);
            m.checked = p.open;
            window.items.push_back(std::move(m));
        }
        window.items.push_back(rule);
        window.items.push_back(item(cmd::ResetLayout));
        out.push_back(std::move(window));
    }

    {
        Menu help{"Help", {}, s.apple ? Menu::Kind::Help : Menu::Kind::Plain};
        help.items = {
            item(cmd::HelpDocs),
            item(cmd::HelpScripting),
            item(cmd::HelpShortcuts),
            rule,
            item(cmd::ReportBug),
        };
        if (!s.apple) {
            help.items.push_back(rule);
            help.items.push_back(item(cmd::About, true, "About Engine"));
        }
        out.push_back(std::move(help));
    }
    return out;
}

}  // namespace edmenu
