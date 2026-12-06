#pragma once
// ── The editor's libgui Ui: its fonts, theme and keymap (WO-105) ────────────
// One place for what every top-level page of the editor draws with (the
// project hub, then the editor), so they look and type the same: Roboto with
// FontAwesome as a fallback face, as the ImGui editor has, and a third face
// from the OS, if it has one, for the shortcut glyphs (⌘ ⇧ ⌥ ⌃).
#include "core/logger.h"
#include "editor/imgui/fa_solid_900.ttf.h"   // the ImGui editor's fonts: data only,
#include "editor/imgui/roboto_regular.ttf.h" // no ImGui in them
#include "editor/libgui/input.h"
#include "editor/libgui/theme.h"

#include <libgui.h>

#include <fstream>
#include <iterator>
#include <vector>

namespace edlg {

// A Ui with the editor's faces, theme and keymap, or nullptr with the reason
// logged. `symbols` holds the OS face's bytes, which the Ui reads for as long
// as it lives: keep it at least that long.
inline LibguiUi* makeEditorUi(std::vector<char>& symbols, uiin::KeyboardConvention keys) {
    symbols.clear();
    for (const char* path : {"/System/Library/Fonts/Apple Symbols.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
                             "C:\\Windows\\Fonts\\seguisym.ttf"}) {
        if (std::ifstream in{path, std::ios::binary}) {
            symbols.assign(std::istreambuf_iterator<char>(in), {});
            if (!symbols.empty()) break;
        }
    }
    const uint8_t* data[] = {s_robotoRegularTtf, s_faSolid900Ttf, (const uint8_t*)symbols.data()};
    const uint64_t lens[] = {sizeof(s_robotoRegularTtf), sizeof(s_faSolid900Ttf), symbols.size()};
    LibguiUi* ui = libgui_ui_new_with_fallbacks(data, lens, symbols.empty() ? 2 : 3);
    if (!ui) {
        LOG_ERROR("Editor", "libgui: %s", libgui_last_error());
        return nullptr;
    }
    if (libgui_set_theme_toml(ui, kThemeToml) != 0) LOG_WARN("Editor", "the libgui theme: %s", libgui_last_error());
    libgui_install_keymap(ui, libguiKeymapFor(keys));
    return ui;
}

}  // namespace edlg
