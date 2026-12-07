#pragma once
// ── native_menu — the OS's own menu bar, where there is one ──────────────────
//
// macOS has one menu bar for the whole screen, and an app whose menus sit in
// its window instead reads as a port from somewhere else. So on macOS the
// editor's menus go there (native_menu_macos.mm, NSMenu); everywhere else this
// does nothing and the editor draws the same menus in its own window.
//
// The menus are data (Menu / MenuItem), built by the caller, so the menu bar
// and an in-window bar draw from one list. The OS asks for them as each menu
// opens (`provider`), so labels and enabled states are always the current
// ones and nothing has to be pushed when the editor's state changes.
//
// Keys: the menu SHOWS each item's key equivalent but never takes the key.
// A key press goes to the window as before, where the app decides (a text
// field takes ⌘C for its text; the editor takes it otherwise). Only the OS's
// own items (Hide, Minimize, Full Screen...) keep their keys, because the app
// never sees those.
//
// A chosen item is handed to `runner` with its command id, from inside the
// OS's event pump: queue it and run it on the next frame, not there.
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace platwin {

// Items the OS performs itself (macOS); the app never runs them.
enum class MenuRole : uint8_t {
    Command,      // the app's: `command` goes to the runner
    Hide, HideOthers, ShowAll,
    Minimize, Zoom, FullScreen,
};

enum MenuKeyMods : uint8_t {
    MenuKeyCommand = 1 << 0,   // ⌘ (the Mac's primary modifier)
    MenuKeyShift   = 1 << 1,
    MenuKeyOption  = 1 << 2,
    MenuKeyControl = 1 << 3,
};

// Key equivalents outside printable characters, as Cocoa spells them
// (NSF1FunctionKey...): a MenuItem's `key` holds one of these, or a
// lower-case character, or is empty.
inline constexpr char32_t kMenuKeyF1        = 0xF704;   // F1..F12 are consecutive
inline constexpr char32_t kMenuKeyBackspace = 0x08;
inline constexpr char32_t kMenuKeyDelete    = 0xF728;   // forward delete
inline constexpr char32_t kMenuKeyReturn    = 0x0D;
inline constexpr char32_t kMenuKeyEscape    = 0x1B;

struct MenuItem {
    std::string label;
    std::string command;          // MenuRole::Command: what the runner gets
    std::string hint;             // the chord spelled for an in-window bar ("⇧⌘S", "Ctrl+S")
    char32_t    key = 0;          // the native key equivalent, or 0
    uint8_t     keyMods = 0;      // MenuKeyMods
    bool        enabled = true;
    bool        checked = false;
    bool        working = true;   // false: shown with a "WIP" badge, never runs
    bool        separator = false;
    MenuRole    role = MenuRole::Command;

    static MenuItem rule() { MenuItem m; m.separator = true; return m; }
};

struct Menu {
    enum class Kind : uint8_t { Plain, App, Window, Help };
    std::string           title;
    std::vector<MenuItem> items;
    Kind                  kind = Kind::Plain;
};

using MenuProvider = std::function<std::vector<Menu>()>;
using MenuRunner   = std::function<void(const std::string& command)>;

// Installs the menu bar. The provider must return the same menus (titles and
// order) every time; their items may change. False where the OS has no
// separate menu bar: draw the menus in the window. Call after the window
// exists (on macOS SDL and GLFW install a default bar of their own first).
bool installNativeMenuBar(MenuProvider provider, MenuRunner runner);
// Puts the OS's default bar back and forgets the callbacks.
void removeNativeMenuBar();
bool nativeMenuBarInstalled();

}  // namespace platwin
