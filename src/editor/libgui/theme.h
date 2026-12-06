#pragma once
// ── The libgui editor's look (WO-105) ───────────────────────────────────────
// The ImGui editor's "matte black" (editor_theme.h) in libgui's terms, so the
// two front ends look alike while both exist. First written for the owner's
// sandbox (experiments/libgui_sandbox/themes/engine_matte.toml); compiled in
// here, because an installed editor has no source tree to read it from.
// Change the accent here and in editor_theme.h together.
namespace edlg {

inline constexpr const char* kThemeToml = R"TOML(
name = "Engine Matte"
extends = "dark"
density = "compact"

[palette]
# The app background shows through the gaps between docked panes and behind
# the toolbar: a dark grey (ImGui's MenuBarBg, 0.13) against matte panels.
bg_app = "#212121"
bg_panel = "#121212"
bg_inset = "#2e2e2e"
surface = "#333333"
surface_hover = "#454545"
surface_active = "#525252"
border = "#ffffff0f"
border_strong = "#ffffff14"
accent = "#3b7dcc"
accent_hover = "#548fd6"
accent_active = "#2f64a3"
text = "#dbdbdb"
text_muted = "#a3a3a3"
text_faint = "#666666"
text_on_accent = "#ffffff"
knob = "#808080"

[metrics]
radius = 3.0
radius_large = 3.0
space = 6.0
control_height = 24.0
row_height = 24.0
tab_height = 28.0
font_size = 15.0
font_size_small = 13.0
font_size_heading = 16.0

[button]
radius = 3.0
border_width = 0.0
highlight = 0.0
fill = { normal = "#333333", hover = "#454545", active = "#525252" }
text = { normal = "#dbdbdb", hover = "#dbdbdb", active = "#dbdbdb" }

[selectable]
radius = 0.0
indicator_width = 0.0
fill_hover = "#ffffff0d"
fill_selected = "#3b7dcc8c"
text = "#dbdbdb"
text_selected = "#dbdbdb"

[text_input]
fill = "#2e2e2e"
border = "#2e2e2e"
border_hover = "#3c3c3c"
border_focus = "#3b7dcc"
radius = 3.0

[slider]
track = "#2e2e2e"
fill = "#3b7dcc"
knob = "#808080"

[tab]
radius = 3.0
bar_fill = "#121212"
fill_active = "#333333"
text = "#8a8a8a"
text_active = "#dbdbdb"
accent = "#3b7dcc"
accent_height = 2.0

[panel]
fill = "#121212"
border = "#ffffff0f"
radius = 0.0

[scrollbar]
thumb = "#424242"
thumb_hover = "#525252"

[splitter]
# The gap between panes. Nothing is drawn in it at rest, so it is bg_app.
size = 4.0
line_hover = "#3b7dcc8c"

[drop_preview]
fill = "#3b7dcc8c"
border = "#3b7dcc"
)TOML";

}  // namespace edlg
