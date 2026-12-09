---
status: as-built
contract: game-ui
kind: c-abi
state: provisional
owner: src/runtime/ui
header: include/eng/eng_ui.h
implementations:
  - real: src/capi/eng_ui.cpp
  - real: src/runtime/ui/game_ui.h#GameUi
  - null: src/capi/eng_ui.cpp#uiOf
tests:
  - tests/eng_ui_test.c
  - tests/game_ui_test.cpp
  - tests/ui_panel_render_test.cpp
  - tests/game_view_ui_test.cpp
covers:
  - include/eng/eng_ui.h
  - src/runtime/ui/game_ui.h
verified: 2026-12-10
---

# game-ui — a game's HUD and menus, on libgui (WO-067)

What a game sees: `engUiBeginFrame` hands it a `LibguiUi*` for this engine
frame, it builds widgets with libgui's own C API (`libgui.h`), and
`engUiEndFrame` hands the frame back. The engine routes the window's pointer,
keys and text into it, draws it over everything the game drew, and sets the
window's cursor from it. `engUiPushNav` feeds a gamepad's (or anything
else's) menu navigation. `engUiNeedsFrame` says when libgui needs a frame
built; the last frame built stays on screen until then, so a still HUD costs
libgui nothing. The sample is `samples/hud_game/`.

A panel is UI on a surface in the world (a console, a cockpit screen):
`engUiCreatePanel` gives a material showing its texture, for an entity drawing
the built-in plane; frames are built between `engUiBeginPanelFrame` and
`engUiEndPanelFrame` as for the screen, gated by `engUiPanelNeedsFrame`. The
window's pointer reaches it through the primary camera's ray (the header says
which way the plane faces). The sample's console is one.

An image is a picture the UI draws (a title's backdrop, an icon):
`engUiCreateImage` takes RGBA8 pixels the game decoded (the engine reads only
cooked files) and returns libgui's texture index for `libgui_painter_image*`
and `libgui_viewport`. `sample_last_rotor`'s title is one.

In the editor's Play the game's screen is the Game View, which shows the
window the project describes (project.json's `"window"`: a fullscreen game's
monitor, letterboxed into the panel; a fixed window at its size; a resizable
one as the panel). The frame's `width` and `height` are that screen's, its
`scale` the pixels the panel shows a unit at, and the UI is drawn over the
Game View's picture. The editor routes what the player does inside the picture
to it, in the screen's units: the pointer (not while the game has captured
it), and the keys while the game has them. It ends with Play. A kit builds its
UI through `eng_libgui/eng_libgui_client.h`: every `libgui_*` call is its own stub,
filled from the engine's libgui by `engLibguiClientLoad` (a copy of libgui
linked into the kit would not own the engine's `LibguiUi`). It is all of libgui
but the docking (`libgui_dock_*`, the editor's), and it sits outside
`include/eng/` because it includes `libgui.h`.
`samples/last_rotor`'s kit shows its HUD this way.

The plan named a service, `engFindService("engine.ui.v1")`. The C API has no
service lookup, so the contract is eleven functions in the `eng` set instead;
"not found" is `ENG_ERROR_UNSUPPORTED`, by name.

## Nothing
`ENG_ERROR_UNSUPPORTED`, with the reason in the last error, from every call
when the engine is headless (a server, a test with no window), or was
built without game UI (`-DENGINE_WITH_GAME_UI=OFF`, or `ENGINE_WITH_RUST=OFF`),
or could not make its UI (bad font, logged). A thread-sanitizer build on Apple
has none (BUG-0243). `out->ui` is then NULL. A game
handles it by showing no UI. With a window but an offscreen renderer the UI is
built and not drawn: `EngUiFrame.drawn` is false. An offscreen renderer
still draws panels (they need no backbuffer).

## Ownership
One UI per engine, made on the first `engUiBeginFrame`, freed by
`engDestroyEngine`. The `LibguiUi*` is the engine's: valid from begin to end,
never freed by the game. Strings and paint callbacks follow libgui's own rules.
A panel is the engine's too, with its own `LibguiUi` (sharing the screen UI's
fonts), texture and material; `engUiDestroyPanel` frees all three, and the
game takes the material off its entities first. At most 4 live at once.
An image is the engine's GPU texture, copied from the game's pixels: freed by
`engUiDestroyImage` or with the UI. At most 64.
`libgui_abi_version` says which libgui the engine linked; a game compares it
with its `LIBGUI_ABI_VERSION` before using `ui`.

## Threading
The main thread only: the frame callback or a system, never a job. Off it,
`ENG_ERROR_WRONG_THREAD` (`engInternalCheckWorld`). libgui itself is not
thread-safe and is never touched by the engine from another thread.

## Timing
Synchronous, and built only when needed. Begin, build, end, then the engine
frame (`engStep` / `engRun`) draws it in the renderer's UI view, after the
scene's views and before the capture copy. A frame left open is ended at the engine frame's end,
with one warning. An engine frame with none built draws the last one again
from libgui's kept mesh (nothing is rebuilt; the draw itself remains, since the
scene under it is redrawn). `engUiNeedsFrame` is true until a first frame, and
when the window's size or scale changed, input is waiting, or libgui asked to
be woken (an animation, a caret); a game builds when it or its own numbers say
so. To show no UI, build an empty frame. Window input waits for the next frame
built (at most 4096 events, then dropped with one warning); `engUiPushNav`
takes effect at the next begin. The UI's clock is its own: time since the last
frame built, clamped to 0–0.25 s. A panel's frame is drawn into its texture
after the scene, so the scene shows it one engine frame after it is built; a
panel not rebuilt keeps its picture.

## Errors
`ENG_ERROR_INVALID_ARGUMENT`: NULL `out` or `out_needed`, unset `struct_size`, a nav value
that is not `ENG_UI_NAV_*`, a panel under 1x1 units, a scale not above 0, over
4096 pixels a side; a panel's entity fails as any entity does (destroyed:
`ENG_ERROR_STALE_HANDLE`). `ENG_ERROR_NOT_FOUND`: a panel never made or
destroyed. `ENG_ERROR_REFUSED`: a second begin with a frame
open, or an end with none; destroying a panel mid-frame; a fifth panel; any panel behind the renderer contract (WO-099). `ENG_ERROR_INTERNAL`: an exception reached the
boundary. On any failure `out->ui` is NULL and nothing is drawn. Known gaps,
not errors: keyboard focus uses the Windows/Linux keymap on every OS (libgui's
C ABI has no focus policy, and on its mac keymap buttons are not Tab stops), so
text editing on macOS uses Ctrl chords; the UI is drawn sRGB, wrong on an HDR
linear backbuffer; Lua has no binding. Panels: lit like any surface (no
unlit material); the ray finds the nearest panel, not what stands in front of
it; keys and nav stay with the screen; libgui's cursor over a panel is not
applied; an OpenGL backend (origin bottom-left) would show a panel upside down.
