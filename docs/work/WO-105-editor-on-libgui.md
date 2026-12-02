---
status: plan
id: WO-105
title: The editor on libgui — every panel at parity, then the default
program: providers
priority: P2
size: L
state: todo
depends: [WO-104, WO-102]
touches:
  - src/editor/main.cpp
  - src/editor/editor_app.h
  - src/editor/CMakeLists.txt
  - src/editor/core
  - src/editor/panels
  - src/editor/gizmo.h
  - src/editor/gizmo_state.h
  - src/editor/project_hub.h
  - src/editor/window_chrome.h
  - src/editor/editor_theme.h
  - src/editor/info.md
  - src/runtime/scripting/engine_api.cpp
source: owner, 2026-12-02 ("switch properly to libgui"); experiments/libgui_sandbox and ~/Developer/engine-experiment read 2026-12-02
---
## Why
The editor is ImGui: about 1 300 `ImGui::` calls in 42 files, plus ImGuizmo for the transform gizmo. libgui was chosen to replace it, and most of the work exists, outside the repository:
- **`experiments/libgui_sandbox`** is the base. It runs on today's `main` (ported to it on 2026-12-02). It draws over the same headless models as the ImGui editor (`src/editor/core`). It has a dock with tabs persisted by fixed ids, and tool windows that detach into their own OS windows and dock again. Its views: hierarchy, inspector (edits end an undo step when the field loses focus), asset browser, console with terminal, internal console, stats, profiler, plugins, input bindings, project settings, a script viewer, and the scene and game views with Play, Pause and Stop.
- **`~/Developer/engine-experiment/engine`** is an older port (September, 192 commits behind, uncommitted). It is the narrower of the two: a top bar, a flat hierarchy, an inspector for name and Transform only, the scene view and a status bar, drawn over the ImGui editor behind `ENGINE_UI=libgui`. Its inspector writes `Transform` straight to the entity, so its edits bypass `UndoStack`; that must not come across. What is worth taking from it:
  - the scene target's supersampling scale read from the window's DPI rather than from backbuffer over panel. This removes a wrong-size recreation of the target on every live resize.
  - the measured title-bar inset and height, rather than hardcoded values.
  - the `ENGINE_UI_SELFTEST` and `ENGINE_UI_SHOT` hooks, as the start of headless panel tests.
  - its live-resize redraw hook is already on `main` as `setLiveResizeHook`.

So this order moves the sandbox into the editor and finishes it. It does not start from scratch.

## Done when
- [ ] parity, each item against the ImGui editor and checked off here as it lands:
  - [ ] dock and tool windows, with the layout persisted in `editor.json`
  - [ ] menu bar and every shortcut in `imgui_shortcuts.h`
  - [ ] project hub
  - [ ] window chrome: the hidden title bar on macOS, and the drawn buttons on Windows
  - [ ] theme and icons
  - [ ] hierarchy: drag to reparent, rename, delete, with undo
  - [ ] inspector: every component, add component, and every edit through `UndoStack`
  - [ ] asset browser
  - [ ] console, internal console and terminal
  - [ ] profiler
  - [ ] plugins, including kits' `onEditorUI`: the `engineUi*` facade gets a libgui backend, so a kit's panel draws unchanged
  - [ ] input bindings and project settings
  - [ ] script viewer
  - [ ] scene view with editor-camera navigation gated on hover, and game view
  - [ ] Play, Pause and Stop with the play boundary (`EditorState::playing()` gates every authoring tool)
- [ ] the transform gizmo without ImGuizmo: translate, rotate and scale, local and world space, snapping, with undo. How it is drawn (libgui primitives over the viewport, or the renderer's debug lines) and how it is picked are decided and recorded here.
- [ ] panels are tested headless: a panel test drives libgui's C ABI over the editor models with no window. `libgui_soft` (its software renderer) is the candidate for screenshot comparisons. The editor's `info.md` stops calling the panels untested.
- [ ] idle cost: an editor with nothing moving does no UI layout or draw work per frame (libgui sleeps when nothing changes), measured with WO-061's pacing if that has landed, or recorded with its number if it has not
- [ ] the editor's screenshot on libgui compared with the ImGui editor's, for the default layout
- [ ] libgui becomes the editor's default; the ImGui path stays selectable until WO-106

## Contract
Nothing in a contract. Kits that draw editor UI through `engineUi*` keep working unchanged; that is a done-when above, not a contract change.
