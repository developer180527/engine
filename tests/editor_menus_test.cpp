// editor_menus_test — the editor's menus as data (editor/core/editor_menus.h).
//
//   - Mac layout: an app menu holding About, Settings and Quit, the OS's own
//     items there and in Window, Window and Help marked for the OS; no Quit
//     in File.
//   - Windows / Linux layout: no app menu, Exit ends File, Project Settings
//     is in Edit, About in Help, no OS items anywhere.
//   - The menus' titles never change with the state (the Mac's menu bar is
//     built from them once).
//   - Every command item names a defined command (its label and keys come
//     from the shortcut map) or a panel.
//   - Built commands are normal items; the rest are WIP; a WIP item is never
//     run by its key either (builtCommand is what the editor asks).
//   - Key equivalents: ⌘S on the Mac is 's' with Command, Ctrl+S elsewhere;
//     Redo is ⇧⌘Z on the Mac; Delete is the Mac's backspace key.
//   - State: Undo names what it undoes and is off with nothing to undo; the
//     current gizmo tool is ticked; Stop is off while editing; a shown panel
//     is ticked and not offered again.
#include "editor/core/editor_menus.h"

#include <cstdio>
#include <set>
#include <string>

namespace { int g_failures = 0; }
#define CHECK(cond, ...) do {                                                       \
    if (!(cond)) { std::printf("  FAIL  " __VA_ARGS__); std::printf("  (%s:%d)\n", __FILE__, __LINE__); ++g_failures; } \
    else { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); }            \
} while (0)

using platwin::Menu;
using platwin::MenuItem;
using platwin::MenuRole;

static const Menu* menuNamed(const std::vector<Menu>& ms, const char* title) {
    for (const Menu& m : ms)
        if (m.title == title) return &m;
    return nullptr;
}
static const MenuItem* itemFor(const std::vector<Menu>& ms, std::string_view command) {
    for (const Menu& m : ms)
        for (const MenuItem& it : m.items)
            if (!it.separator && it.command == command) return &it;
    return nullptr;
}
static int countCommand(const Menu& m, std::string_view command) {
    int n = 0;
    for (const MenuItem& it : m.items) n += !it.separator && it.command == command;
    return n;
}
static bool hasRole(const Menu& m, MenuRole r) {
    for (const MenuItem& it : m.items)
        if (!it.separator && it.role == r) return true;
    return false;
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("editor_menus_test\n");

    shortcuts::ShortcutMap mac(uiin::KeyboardConvention::Apple), pc(uiin::KeyboardConvention::Pc);
    shortcuts::defineEditorCommands(mac);
    shortcuts::defineEditorCommands(pc);

    edmenu::MenuState s;
    s.panels = {{"1", "Scene View", true}, {"2", "Profiler", false}};

    std::printf("\n-- Mac --\n");
    s.apple = true;
    const std::vector<Menu> m = edmenu::editorMenus(s, mac);
    CHECK(!m.empty() && m[0].kind == Menu::Kind::App, "the first menu is the app menu");
    CHECK(countCommand(m[0], cmd::Quit) == 1 && countCommand(m[0], cmd::About) == 1 &&
          countCommand(m[0], cmd::Settings) == 1, "it holds Quit, About and Settings");
    CHECK(hasRole(m[0], MenuRole::Hide) && hasRole(m[0], MenuRole::HideOthers) && hasRole(m[0], MenuRole::ShowAll),
          "and the OS's Hide, Hide Others and Show All");
    CHECK(menuNamed(m, "File") && countCommand(*menuNamed(m, "File"), cmd::Quit) == 0, "File has no Quit");
    const Menu* win = menuNamed(m, "Window");
    CHECK(win && win->kind == Menu::Kind::Window && hasRole(*win, MenuRole::Minimize) &&
          hasRole(*win, MenuRole::Zoom) && hasRole(*win, MenuRole::FullScreen),
          "Window is the OS's window menu, with Minimize, Zoom and Full Screen");
    CHECK(menuNamed(m, "Help") && menuNamed(m, "Help")->kind == Menu::Kind::Help, "Help is the OS's help menu");
    const MenuItem* save = itemFor(m, cmd::Save);
    CHECK(save && save->key == U's' && save->keyMods == platwin::MenuKeyCommand, "Save is ⌘S");
    const MenuItem* redo = itemFor(m, cmd::Redo);
    CHECK(redo && redo->key == U'z' && redo->keyMods == (platwin::MenuKeyCommand | platwin::MenuKeyShift),
          "Redo is ⇧⌘Z");
    const MenuItem* del = itemFor(m, cmd::Delete);
    CHECK(del && del->key == platwin::kMenuKeyBackspace && del->keyMods == 0, "Delete is the Mac's delete key");

    std::printf("\n-- Windows / Linux --\n");
    s.apple = false;
    const std::vector<Menu> p = edmenu::editorMenus(s, pc);
    CHECK(!p.empty() && p[0].title == "File", "File comes first: no app menu");
    bool osItems = false;
    for (const Menu& mm : p) {
        osItems = osItems || mm.kind != Menu::Kind::Plain;
        for (const MenuItem& it : mm.items) osItems = osItems || (!it.separator && it.role != MenuRole::Command);
    }
    CHECK(!osItems, "no menu or item belongs to the OS");
    const Menu* file = menuNamed(p, "File");
    CHECK(file && !file->items.empty() && file->items.back().command == cmd::Quit &&
          file->items.back().label == "Exit", "Exit ends File");
    CHECK(menuNamed(p, "Edit") && countCommand(*menuNamed(p, "Edit"), cmd::Settings) == 1, "Project Settings is in Edit");
    CHECK(menuNamed(p, "Help") && countCommand(*menuNamed(p, "Help"), cmd::About) == 1, "About is in Help");
    const MenuItem* psave = itemFor(p, cmd::Save);
    CHECK(psave && psave->hint == pc.spell(cmd::Save) && psave->keyMods == platwin::MenuKeyControl,
          "Save is Ctrl+S (%s)", psave ? psave->hint.c_str() : "");

    std::printf("\n-- Every item --\n");
    std::set<std::string> defined;
    for (const auto& c : pc.commands()) defined.insert(c.id);
    int items = 0, wip = 0, unnamed = 0, wrongWip = 0;
    for (const auto* menus : {&m, &p})
        for (const Menu& mm : *menus)
            for (const MenuItem& it : mm.items) {
                if (it.separator || it.role != MenuRole::Command) continue;
                ++items;
                const bool panel = it.command.rfind(std::string(cmd::WindowTabPrefix), 0) == 0;
                if (!panel && !defined.count(it.command)) { ++unnamed; std::printf("  (undefined: %s)\n", it.command.c_str()); }
                if (it.working != edmenu::builtCommand(it.command)) ++wrongWip;
                wip += !it.working;
            }
    CHECK(unnamed == 0, "each of %d items names a defined command or a panel", items);
    CHECK(wrongWip == 0 && wip > 0, "WIP is exactly the unbuilt commands (%d WIP)", wip);
    CHECK(!itemFor(p, cmd::SelectAll)->working && itemFor(p, cmd::Save)->working &&
          itemFor(p, cmd::NewScene)->working && itemFor(p, cmd::CreateCube)->working,
          "Select All is WIP; Save, New Scene and Cube are built");

    std::printf("\n-- State --\n");
    edmenu::MenuState a = s, b = s;
    a.canUndo = false;
    b.canUndo = true; b.undoWhat = "Move Entity"; b.editing = false; b.paused = true; b.hasSelection = true;
    b.tool = edmenu::MenuState::Tool::Rotate; b.panels[1].open = true;
    const std::vector<Menu> ma = edmenu::editorMenus(a, pc), mb = edmenu::editorMenus(b, pc);
    bool sameTitles = ma.size() == mb.size();
    for (size_t i = 0; sameTitles && i < ma.size(); ++i) sameTitles = ma[i].title == mb[i].title && ma[i].kind == mb[i].kind;
    CHECK(sameTitles, "the titles do not change with the state");
    CHECK(!itemFor(ma, cmd::Undo)->enabled && itemFor(mb, cmd::Undo)->enabled &&
          itemFor(mb, cmd::Undo)->label == "Undo Move Entity", "Undo names what it undoes, off with nothing to undo");
    CHECK(!itemFor(ma, cmd::Stop)->enabled && itemFor(mb, cmd::Stop)->enabled, "Stop is off while editing");
    CHECK(itemFor(mb, cmd::PlayPause)->label == "Resume", "Play reads Resume while paused");
    CHECK(itemFor(mb, cmd::GizmoRotate)->checked && !itemFor(mb, cmd::GizmoTranslate)->checked, "the gizmo's tool is ticked");
    const MenuItem* prof = itemFor(mb, std::string(cmd::WindowTabPrefix) + "2");
    CHECK(prof && prof->checked && !prof->enabled && prof->label == "Profiler", "a shown panel is ticked, not offered again");
    CHECK(!itemFor(mb, cmd::Duplicate)->enabled, "no authoring while playing (Duplicate is off)");

    if (g_failures) {
        std::printf("\neditor_menus_test: %d FAILURE(S)\n", g_failures);
        return 1;
    }
    std::printf("\neditor_menus_test: all passed\n");
    return 0;
}
