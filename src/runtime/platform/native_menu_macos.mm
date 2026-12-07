// ── native_menu_macos — the editor's menus in the Mac's menu bar ─────────────
// See native_menu.h. Compiled with ARC (src/CMakeLists.txt).
//
// Each top-level menu is built empty and filled by its delegate as it opens
// (menuNeedsUpdate:), from the provider: the labels and enabled states are
// the ones of that moment, and nothing is rebuilt while the editor runs.
//
// The app's menus are EngKeylessMenu: performKeyEquivalent: answers NO, so a
// key press with ⌘ is never taken by the menu and reaches the window (SDL),
// where the editor decides what it means. NSMenu's own implementation asks
// each submenu in turn, so the OS's items in plain NSMenus (Hide ⌘H,
// Minimize ⌘M, Enter Full Screen) keep their keys.
#include "runtime/platform/native_menu.h"

#import <Cocoa/Cocoa.h>

#include <memory>

namespace {

struct State {
    platwin::MenuProvider provider;
    platwin::MenuRunner   runner;
    NSMenu*               previous = nil;   // the bar SDL / GLFW installed
    std::vector<platwin::Menu> titles;      // the shape: titles, kinds, order
};
std::unique_ptr<State> g_state;

NSString* str(const std::string& s) { return [NSString stringWithUTF8String:s.c_str()] ?: @""; }

NSString* keyString(char32_t k) {
    if (!k) return @"";
    unichar c[2];
    if (k <= 0xFFFF) { c[0] = (unichar)k; return [NSString stringWithCharacters:c length:1]; }
    return @"";
}

NSEventModifierFlags modsOf(uint8_t m) {
    NSEventModifierFlags f = 0;
    if (m & platwin::MenuKeyCommand) f |= NSEventModifierFlagCommand;
    if (m & platwin::MenuKeyShift)   f |= NSEventModifierFlagShift;
    if (m & platwin::MenuKeyOption)  f |= NSEventModifierFlagOption;
    if (m & platwin::MenuKeyControl) f |= NSEventModifierFlagControl;
    return f;
}

}  // namespace

@interface EngKeylessMenu : NSMenu
@end
@implementation EngKeylessMenu
- (BOOL)performKeyEquivalent:(NSEvent*)event {
    (void)event;
    return NO;   // shown, never taken: the window's key handling decides
}
@end

@interface EngMenuController : NSObject <NSMenuDelegate>
@end

@implementation EngMenuController

- (void)run:(NSMenuItem*)sender {
    NSString* cmd = sender.representedObject;
    if (!g_state || !g_state->runner || ![cmd isKindOfClass:[NSString class]]) return;
    g_state->runner(std::string(cmd.UTF8String));
}

- (NSMenuItem*)itemFor:(const platwin::MenuItem&)it {
    using platwin::MenuRole;
    if (it.separator) return [NSMenuItem separatorItem];
    NSMenuItem* mi = [[NSMenuItem alloc] initWithTitle:str(it.label) action:nil keyEquivalent:keyString(it.key)];
    mi.keyEquivalentModifierMask = modsOf(it.keyMods);
    switch (it.role) {
    case MenuRole::Command:
        mi.target = self;
        mi.action = @selector(run:);
        mi.representedObject = str(it.command);
        break;
    // The OS's own: sent up the responder chain, or to NSApp.
    case MenuRole::Hide:       mi.target = NSApp; mi.action = @selector(hide:); break;
    case MenuRole::HideOthers: mi.target = NSApp; mi.action = @selector(hideOtherApplications:); break;
    case MenuRole::ShowAll:    mi.target = NSApp; mi.action = @selector(unhideAllApplications:); break;
    case MenuRole::Minimize:   mi.action = @selector(performMiniaturize:); break;
    case MenuRole::Zoom:       mi.action = @selector(performZoom:); break;
    case MenuRole::FullScreen: mi.action = @selector(toggleFullScreen:); break;
    }
    // A WIP item: greyed, with a badge saying why (macOS 14's menu badges;
    // before that, the word after the title in the secondary colour).
    const bool live = it.enabled && it.working;
    mi.enabled = it.role == MenuRole::Command ? live : YES;
    if (!it.working) {
        if (@available(macOS 14.0, *)) {
            mi.badge = [[NSMenuItemBadge alloc] initWithString:@"WIP"];
        } else {
            NSMutableAttributedString* t = [[NSMutableAttributedString alloc]
                initWithString:str(it.label)
                    attributes:@{NSForegroundColorAttributeName: NSColor.disabledControlTextColor,
                                 NSFontAttributeName: [NSFont menuFontOfSize:0]}];
            [t appendAttributedString:[[NSAttributedString alloc]
                initWithString:@"   WIP"
                    attributes:@{NSForegroundColorAttributeName: NSColor.tertiaryLabelColor,
                                 NSFontAttributeName: [NSFont systemFontOfSize:[NSFont smallSystemFontSize]]}]];
            mi.attributedTitle = t;
        }
    }
    mi.state = it.checked ? NSControlStateValueOn : NSControlStateValueOff;
    return mi;
}

// Fills one top-level menu from the provider, as it opens.
- (void)menuNeedsUpdate:(NSMenu*)menu {
    if (!g_state || !g_state->provider) return;
    const NSInteger index = menu.supermenu ? [menu.supermenu indexOfItemWithSubmenu:menu] : -1;
    if (index < 0) return;
    const std::vector<platwin::Menu> menus = g_state->provider();
    if ((size_t)index >= menus.size()) return;
    [menu removeAllItems];
    for (const platwin::MenuItem& it : menus[(size_t)index].items) [menu addItem:[self itemFor:it]];
}

@end

namespace {
EngMenuController* g_controller = nil;
}

namespace platwin {

bool installNativeMenuBar(MenuProvider provider, MenuRunner runner) {
    if (![NSThread isMainThread] || !provider) return false;
    @autoreleasepool {
        if (!g_state) {
            g_state = std::make_unique<State>();
            g_state->previous = NSApp.mainMenu;
        }
        g_state->provider = std::move(provider);
        g_state->runner = std::move(runner);
        g_state->titles = g_state->provider();
        if (!g_controller) g_controller = [EngMenuController new];

        NSMenu* bar = [[NSMenu alloc] initWithTitle:@""];
        for (const Menu& m : g_state->titles) {
            // The app's own menus never take a key; the App, Window and Help
            // menus hold the OS's items, whose keys must keep working.
            const bool keyless = m.kind == Menu::Kind::Plain;
            NSMenu* sub = keyless ? [[EngKeylessMenu alloc] initWithTitle:str(m.title)]
                                  : [[NSMenu alloc] initWithTitle:str(m.title)];
            sub.autoenablesItems = NO;   // the items' own enabled flags hold
            sub.delegate = g_controller;
            // Filled once now as well: a menu the OS consults for keys before
            // it was ever opened (Hide ⌘H) must already have its items.
            for (const MenuItem& it : m.items) [sub addItem:[g_controller itemFor:it]];
            NSMenuItem* top = [[NSMenuItem alloc] initWithTitle:str(m.title) action:nil keyEquivalent:@""];
            top.submenu = sub;
            [bar addItem:top];
            if (m.kind == Menu::Kind::Window) NSApp.windowsMenu = sub;   // the OS lists the windows in it
            if (m.kind == Menu::Kind::Help) NSApp.helpMenu = sub;        // and puts its search field here
        }
        NSApp.mainMenu = bar;
    }
    return true;
}

void removeNativeMenuBar() {
    if (!g_state) return;
    @autoreleasepool {
        NSApp.mainMenu = g_state->previous;
    }
    g_state.reset();
}

bool nativeMenuBarInstalled() { return g_state != nullptr; }

}  // namespace platwin
