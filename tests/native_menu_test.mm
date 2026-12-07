// native_menu_test — the editor's menus in the Mac's menu bar (macOS only).
//
// The editor's real menus (editor/core/editor_menus.h) installed through
// runtime/platform/native_menu_macos.mm, and NSApp.mainMenu read back:
//   - one top-level item per menu, in order; Window and Help are the OS's
//     window and help menus;
//   - key equivalents shown (⌘S on Save), and the app's menus never take a
//     key (performKeyEquivalent: answers NO), while the OS's Hide ⌘H is a
//     plain menu item that keeps its key;
//   - a WIP item is disabled and badged; a working one runs its command
//     through the runner;
//   - a menu is refilled as it opens: Undo's label follows the editor;
//   - removing the bar puts the previous one back.
#include "editor/core/editor_menus.h"
#include "runtime/platform/native_menu.h"

#import <Cocoa/Cocoa.h>

#include <cstdio>
#include <string>
#include <vector>

namespace { int g_failures = 0; }
#define CHECK(cond, ...) do {                                                       \
    if (!(cond)) { std::printf("  FAIL  " __VA_ARGS__); std::printf("  (%s:%d)\n", __FILE__, __LINE__); ++g_failures; } \
    else { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); }            \
} while (0)

static NSMenuItem* findItem(NSMenu* m, NSString* title) {
    for (NSMenuItem* it in m.itemArray)
        if ([it.title isEqualToString:title]) return it;
    return nil;
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("native_menu_test\n");
    @autoreleasepool {
        [NSApplication sharedApplication];
        NSMenu* before = [[NSMenu alloc] initWithTitle:@"before"];
        NSApp.mainMenu = before;

        shortcuts::ShortcutMap keys(uiin::KeyboardConvention::Apple);
        shortcuts::defineEditorCommands(keys);
        edmenu::MenuState state;
        state.apple = true;
        std::vector<std::string> ran;

        const bool ok = platwin::installNativeMenuBar([&] { return edmenu::editorMenus(state, keys); },
                                                      [&](const std::string& c) { ran.push_back(c); });
        CHECK(ok && platwin::nativeMenuBarInstalled(), "the bar installs");
        const std::vector<platwin::Menu> menus = edmenu::editorMenus(state, keys);
        NSMenu* bar = NSApp.mainMenu;
        bool order = bar && (size_t)bar.numberOfItems == menus.size();
        for (size_t i = 0; order && i < menus.size(); ++i)
            order = [[bar itemAtIndex:(NSInteger)i].title isEqualToString:@(menus[i].title.c_str())];
        CHECK(order, "one top-level item per menu, in order (%zu)", menus.size());

        NSMenu* file = findItem(bar, @"File").submenu;
        NSMenu* edit = findItem(bar, @"Edit").submenu;
        NSMenu* app = [bar itemAtIndex:0].submenu;
        CHECK(NSApp.windowsMenu == findItem(bar, @"Window").submenu && NSApp.helpMenu == findItem(bar, @"Help").submenu,
              "Window and Help are the OS's window and help menus");

        NSMenuItem* save = findItem(file, @"Save Scene");
        CHECK(save && [save.keyEquivalent isEqualToString:@"s"] &&
              save.keyEquivalentModifierMask == NSEventModifierFlagCommand, "Save shows ⌘S");
        NSEvent* cmdS = [NSEvent keyEventWithType:NSEventTypeKeyDown location:NSZeroPoint
                                    modifierFlags:NSEventModifierFlagCommand timestamp:0 windowNumber:0 context:nil
                                       characters:@"s" charactersIgnoringModifiers:@"s" isARepeat:NO keyCode:1];
        CHECK(![file performKeyEquivalent:cmdS] && ran.empty(),
              "File never takes ⌘S: the key goes to the window, where a text field can have it");
        NSMenuItem* hide = findItem(app, @"Hide Engine");
        CHECK(hide && [hide.keyEquivalent isEqualToString:@"h"] && hide.action == @selector(hide:) &&
              ![app isKindOfClass:NSClassFromString(@"EngKeylessMenu")], "Hide ⌘H is the OS's, and keeps its key");

        NSMenuItem* selectAll = findItem(edit, @"Select All");
        bool badged = true;
        if (@available(macOS 14.0, *)) badged = selectAll.badge != nil;
        CHECK(selectAll && !selectAll.enabled && badged, "Select All (WIP) is disabled and badged");

        CHECK(save.enabled && save.target && save.action, "Save is a working item");
        [NSApp sendAction:save.action to:save.target from:save];
        CHECK(ran.size() == 1 && ran[0] == cmd::Save, "choosing it hands file.save to the runner");

        state.canUndo = true;
        state.undoWhat = "Move Entity";
        [edit.delegate menuNeedsUpdate:edit];
        NSMenuItem* undo = [edit itemAtIndex:0];
        CHECK([undo.title isEqualToString:@"Undo Move Entity"] && undo.enabled,
              "Edit is refilled as it opens: Undo names what it undoes (%s)", undo.title.UTF8String);

        platwin::removeNativeMenuBar();
        CHECK(NSApp.mainMenu == before && !platwin::nativeMenuBarInstalled(), "removing it puts the previous bar back");
    }
    if (g_failures) {
        std::printf("\nnative_menu_test: %d FAILURE(S)\n", g_failures);
        return 1;
    }
    std::printf("\nnative_menu_test: all passed\n");
    return 0;
}
