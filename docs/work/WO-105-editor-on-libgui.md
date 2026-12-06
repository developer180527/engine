---
status: plan
id: WO-105
title: The editor on libgui — every panel at parity, then the default
program: providers
priority: P1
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
  - src/editor/libgui
  - CMakeLists.txt
  - scripts/check_gpu_seam.py
  - tests/CMakeLists.txt
  - tests/editor_libgui_panels_test.cpp
  - src/runtime/scripting/engine_api.cpp
  - src/editor/undo_stack.h
  - src/scene/component_schema.h
  - tests/editor_undo_test.cpp
  - tests/editor_gizmo_test.cpp
  - src/editor/editor_icons.h
  - scripts/audit_baseline.json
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
  - [x] project hub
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
- [x] the transform gizmo without ImGuizmo: translate, rotate and scale, local and world space, snapping, with undo. How it is drawn (libgui primitives over the viewport, or the renderer's debug lines) and how it is picked are decided and recorded here. Decided: drawn with libgui's painter (lines, polylines, filled polygons) in the Scene View's own leaf, over the scene texture, so it costs nothing in the renderer and is drawn only when the UI is; picked in screen space (distance to the projected arrow, ring or box, inside a plane's quad), dragged in world space (the pointer's ray against the axis line, or against the plane or the ring's plane); scale is dragged in screen space along the axis as drawn. `editor/core/transform_gizmo.h`, UI-free.
- [ ] panels are tested headless: a panel test drives libgui's C ABI over the editor models with no window. `libgui_soft` (its software renderer) is the candidate for screenshot comparisons. The editor's `info.md` stops calling the panels untested.
- [ ] idle cost: an editor with nothing moving does no UI layout or draw work per frame (libgui sleeps when nothing changes), measured with WO-061's pacing if that has landed, or recorded with its number if it has not
- [ ] the editor's screenshot on libgui compared with the ImGui editor's, for the default layout
- [ ] libgui becomes the editor's default; the ImGui path stays selectable until WO-106

## Contract
Nothing in a contract. Kits that draw editor UI through `engineUi*` keep working unchanged; that is a done-when above, not a contract change.

## Log
- 2026-12-06 started, in slices, each committed with both editors working: (1) the editor's UI-free half shared; (2) the libgui shell: a build option, the window, theme and fonts, dock and menu bar, Scene and Game views, Play and Stop, `--smoke`; (3) the panels one by one, from the sandbox and the ImGui code, each with a headless test; then the gizmo, tool windows, the hub, the idle-cost check, the screenshot comparison and the default.
- 2026-12-06 slice 1: `EditorSession` (`src/editor/core/session.h`) holds what `EditorApp` did that is not drawing: boot, the project and scene, Save, Play, Pause, Stop, a kit's quit and a kit that failed to load, the commands, the redraw reasons and frame caps (a front end reports its `UiActivity` and focus), the scene target's size, the world's tick and the Game View's camera. `EditorApp` is the ImGui front end over it, 375 lines shorter. `editor_session_test` drives it headless; `editor --smoke` passes on it. `EditorPrefs` no longer includes ImGui, so `editor_prefs_test` links none.
- 2026-12-06 slice 2: the libgui editor's shell, `LibguiEditor` (`src/editor/libgui/`) over `EditorSession`. `ENGINE_EDITOR_UI` (imgui, the default for now, or libgui) picks which front end is `build/editor`; the other builds as `editor_libgui` or `editor_imgui`, so neither rots. It has the ImGui editor's theme and fonts, the dock in its default layout (the panels not yet moved say so), a menu bar (File, Edit, Window), Play, Pause and Stop, the Scene View with the fly camera, and the Game View; Esc stops Play. bgfx is in one file, `ui_draw.cpp`, behind a header that names none (allowed in `check_gpu_seam.py` beside the ImGui backend). `editor_libgui --smoke` passes 12 checks (`editor_libgui_smoke`, label gui), including drawing about once a second when left alone (3 frames in 3 s). Not yet: tool windows (a torn-off tab floats inside the main window), the layout saved, the project hub (it opens the project named or the last one), the hidden title bar, the cursor captured for a game's mouse-look, and the Settings window.
- 2026-12-06 slice 3, part 1: the Hierarchy and the Inspector on libgui (`src/editor/libgui/panels/`), over the same models as the ImGui panels. Hierarchy: the tree, select, "+ Add", a row's menu (Select, Unparent, Delete), drag onto a row to reparent and below the rows to unparent; Delete deletes the selection unless a text field has the key. Inspector: every ImGui section in the same order (Name and parent, Transform, Spinner, Mesh and Material, Camera, Light, RigidBody with fit-to-mesh, Character Controller, Script with Pick, Animation, reflected and C kit components, kept components, "+ Add Component" with search), and the same undo: one step per continuous edit (`inspector_edits.h` follows libgui's `active` the way ImGui's activated/deactivated were followed; the "before" is taken before the widget's value is written, so a slider that jumps on the press undoes to where it was). `editor_libgui_panels_test` drives both with a real libgui Ui and no window: 21 checks, including a drag on Position X as one exact undo step and a drag reparenting a row. Found on the way: BUG-0258 (the saved selection was never restored, in either editor). The default layout's right column is wider (30%), so X, Y and Z fit; a field is never narrower than its text. Not yet: dropping a script or an animation file from Assets onto its slot (with the Assets panel).
- 2026-12-06 slice 3, part 2: the rest of the panels, from the sandbox (`src/editor/libgui/panels/`). Assets (`asset_browser_view.h`, over `ab::AssetBrowserModel`): the folder tree, the files with their type and cook state, details, New Folder and New Script, Refresh, a file's menu (Open, Rename, Duplicate, Reveal, Delete) with its dialogs; a double-click spawns a model (not while playing) or opens a script in a tab of its own. A file row is a drag source: a .lua onto the Inspector's Script slot sets the script (relative to the project), any file onto the Animation slot is the clip asset (bound to the skeleton when one is loaded), each one undo step. libgui's drag carries a number, so the value is the path's id and the panel keeps the path (`asset_drag.h`). The tool panels (`tool_views.h`): Console (Log and Terminal), Internal Console (recording engine detail only while shown), Stats (with the camera and the redraw reason, as the ImGui one), Profiler (drawn every frame while shown), Plug-ins with kits, Input Bindings, Project Settings (also on the Settings shortcut, with the live test while playing). The ones not in the default layout come from the Window menu, which no longer adds a tab already there (the dock has no close button yet, so it showed twice). `editor_libgui_panels_test` adds the Assets panel: 31 checks, including both drops and their undo. Found on the way: BUG-0259 (undoing a Script's first path crashed, in either editor). Not yet: the Plug-ins panel's per-plugin windows (with tool windows), closing a tab, the grid view's thumbnails.
- 2026-12-06 slice 4, tool windows and the saved layout: a tab dragged onto the desktop becomes an OS window of its own (`IPlatform::createToolWindow`, GLFW and SDL3), with its own libgui Ui sharing the main one's fonts, theme and keymap, its own input, cursor and text field, and drawn into its own swapchain (`EditorUiDraw::addWindow`/`drawWindow`, views 201 on); dragged back it docks, and its close button sends its tabs to the main window. libgui's dock says which windows exist and the editor makes the OS match, retiring an OS window three frames after its GPU target. The Scene View works from any window: the fly camera reads the window it is drawn in. The layout, torn-off windows included, is saved on quit to `~/.engine/editor_layout_libgui.toml` (per user, as the ImGui layout) and restored at start; a script's tab is kept as a `# code <id> <path>` line above it and reopened; a layout libgui refuses falls back to the default; Window > Reset Layout puts the default back. `editor_libgui --smoke` adds 4 checks on both backends (16): the Hierarchy's tab dragged onto the desktop (the smoke's own pointer) becomes a tool window and draws there, closing it docks the tab again, and the saved layout restores as it was. Not yet: a tool window's title is "Editor" (IToolWindow has no title setter), where a torn-off window was is not saved (libgui leaves it to the host), an asset dragged from one window onto a panel in another does not drop (a libgui drag lives in one Ui), and closing a single tab.
- 2026-12-06 slice 5, the hub, the title bar, mouse-look and Settings: with no project named, `editor_libgui` opens the project hub (`libgui/project_hub.h`) on its window before the editor exists: the known projects (select, double-click or Open, Remove from list), a folder by path, and New Project from a template through the same `project::create` as the CLI. The title bar is hidden as in the ImGui editor (`cfg.hideTitleBar`): the menu bar (and the hub's band) starts past the window buttons, is a drag strip that moves the window and zooms it on a double-click, names the project, and draws its own buttons where the OS needs them (`libgui/chrome.h`, over `runtime/platform/title_bar.h`). The fonts, theme and keymap are made once in `libgui/editor_ui.h`, shared by the hub and the editor. Play captures the cursor for a game's mouse-look when the Game View is in the main window (and again on a click into it); the first Esc frees it, the second stops Play, and losing focus frees it, as in the ImGui editor. File has Reload Scene, Edit names the step Undo and Redo will take and has Delete. The Settings window is Project Settings on the Settings shortcut (slice 3). `editor_libgui --smoke` adds the capture, Esc and Stop checks on both backends (18 on GLFW); `editor_libgui_panels_test` adds the hub (38): New Project, a name and Create make and pick the project and list it; a new hub lists it; Open path on a folder with no project says so; a double-click opens it. Found on the way: the hub drew one frame and then waited, and that frame never reached the screen (a blank window); it now draws for a moment after each reason, through the editor's `edui::Redraw`. Not yet: the drawn window buttons are unchecked on Windows; a tool window has the OS title bar.
- 2026-12-06 slice 6, the transform gizmo on libgui: the ImGui editor's gizmo is ImGuizmo, so its drawing and picking do not come across; its edit does. `editor/core/transform_gizmo.h` (UI-free) has both: `Manipulator` picks and drags translate (axes and planes), rotate (rings) and scale (axes and the centre, all three) from a camera, in local or world space, with snapping (0.5 m, 15 degrees, 0.1 by default), and gives back what to draw; `target`/`write` are the edit lifted from `editor/gizmo.h` (the selection's world pose through its parent chain, written back while dragging, one undo step on release, nothing while playing), which the ImGui gizmo now uses too, passing its snapping to ImGuizmo. The libgui Scene View is one leaf painting the scene texture with the gizmo over it (`libgui/gizmo_view.h`), under a row of tools: Move, Rotate, Scale, Local or World, Snap (the toggle, flipped while Cmd or Ctrl is held). The tool keys are editor commands now (`gizmo.translate` T, `gizmo.rotate` R, `gizmo.scale` Y, `gizmo.space` X), so both editors take them through the shortcut map and they can be rebound; neither runs them while a text field has the keyboard. `editor_gizmo_test` (25 checks): each handle picked where it is drawn and dragged, along its axis or plane only, snapped in whole steps, local against world on a turned box, a child moved in its parent's space, each drag one undo step, nothing while playing. `editor_libgui --smoke` adds 4 (22 on GLFW and SDL3): the gizmo is drawn on the selection, its X arrow pressed and dragged through the window's own input moves it as one undo step, which undoes, and the Rotate command. The audit's accepted bx include moved from `editor/gizmo.h` to the core with the code (`audit_baseline.json`; the update also dropped a KIT-01 entry already fixed). Not yet: the ImGui gizmo after the move is checked by build and smoke only (the smoke does not drag ImGuizmo); clicking an object in the Scene View to select it (neither editor does).
