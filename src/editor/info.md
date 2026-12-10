---
status: as-built
tier: prototype
verified: 2026-12-11
covers:
  - src/editor/
tests:
  - tests/editor_redraw_test.cpp  # when a frame is drawn
  - tests/editor_undo_test.cpp    # UndoStack: the editor's most consequential logic
  - tests/editor_prefs_test.cpp   # editor.json, untrusted on the project-open path
  - tests/editor_session_test.cpp # EditorSession: project, Play, Save, commands, redraw reasons
  - tests/editor_libgui_panels_test.cpp # libgui Hierarchy, Inspector, Assets and the project hub, driven headless
  - tests/editor_gizmo_test.cpp   # the transform gizmo: pick, drag, snap, local/world, parent, undo
  - tests/editor_layout_test.cpp  # laying out: pick, rest on a surface, grid snap, Duplicate in place and in a row
  - tests/editor_prefab_test.cpp  # prefabs: create, place, apply, revert, a duplicated instance, save and reopen
  - tests/editor_nav_test.cpp     # Bake Navigation: one undo step, stale, saved, loaded by Play
  - tests/editor_play_from_test.cpp # Play from Here and from Selection, with the game's kit; Stop as it was
---
# Editor

## Tested surface
Two lanes, both headless — no window, no ImGui context, no GPU.

**`editor_undo_test`** — `UndoStack`. The most consequential logic in the
editor: a wrong undo silently destroys authored work, and the user's only
signal is a scene that is subtly wrong later. 37 assertions over index
bookkeeping, redo-tail truncation, `kMaxDepth` eviction (the front-eviction /
back-index arithmetic is right until it is off by one), delete/undo preserving
the ORIGINAL EntityId — the guarantee that keeps earlier commands in the stack
resolving — parent links surviving a delete, reparent refusing to build a
cycle, component toggle round-trips, and commands whose target has since been
destroyed degrading to a logged no-op. It passed all of them on the first run;
the value is that it now cannot regress silently.

One assertion is deliberately indirect: a delete/undo of an entity with a
`Camera` must restore the camera, even though `UndoStack` never names that
component. That is proof the snapshot really does go through the shared
`EntitySerde` table rather than a private copy — the design guarantee the
header claims.

**`editor_prefs_test`** — `editor.json`. The one piece of editor state that
comes back FROM DISK, which puts it in the same category as the scene
deserializers. It found a live crash: `{"camera":{"position":[]}}` **segfaulted**
`EditorPrefs::load`. The `try { ... } catch (...) {}` around it reads as total
safety and is not — nlohmann's const `operator` is undefined
behaviour out of range, not an exception, so nothing was there to catch. This
is on the project-OPEN path, so a corrupt `editor.json` made the project
impossible to open.

That was the fourth instance of one defect (five sites in
`scene/entity_serializer.h`, `UndoStack::desTf`, and this), so the fix is a
shared `core/json_read.h` rather than a fourth copy of the same three lines.

## Purpose
The editor application on top of the `engine_runtime` SDK: `build/editor` is the libgui one wherever libgui links (`ENGINE_EDITOR_UI` empty; game UI on), the ImGui one otherwise or when asked (`-DENGINE_EDITOR_UI=imgui`), and the other front end builds beside it as `editor_imgui` or `editor_libgui`. ImGui is deprecated (DR-0045): nothing new is built in it; new editor UI is libgui's (WO-105). What a front end does that is not drawing (the project, Play, Pause, Stop, Save, the commands, when to draw, the scene target's size, the world's tick) is `EditorSession` (`core/session.h`); `EditorApp` is the ImGui front end over it; `LibguiEditor` (`libgui/`, WO-105) is the libgui one (panels torn off into OS tool windows, the layout saved per user, its own project hub, the menu bar in the hidden title bar's place, the transform gizmo drawn with libgui's painter over `core/transform_gizmo.h`, which the ImGui gizmo shares), built as `editor` or `editor_libgui` by `ENGINE_EDITOR_UI`. This is the
only layer that links ImGui/ImGuizmo — the runtime stays UI-free. The libgui editor draws through the renderer behind the contract (WO-099): `libgui/editor_views.h` makes the Scene and Game Views editor-viewport surfaces shown as UI images, and `libgui/ui_draw.cpp` hands each window's frame on as a UI list; Play's world is read while it runs. The ImGui editor keeps `IRenderer` until WO-106.

## Laying out (WO-126)
`core/layout.h`, GUI-free, both front ends: the pointer's ray; `pick` (a mesh
by its bounds, turned, scaled and parented; an entity with no mesh by a
0.3 m sphere; the demo grid never); `restOn`/`placeOn` (an entity's bounds
against a surface along its normal, in its parent's space); grid snapping
across a surface; `duplicate` (a tree, new ids, references inside it pointing
at the copy). Duplicate (Cmd+D) runs in `EditorSession::runCommand`, and again
on a copy that was moved puts the next one the same step on. In the libgui
Scene View a click off the gizmo selects, pressing on the selection and
dragging slides it over the surfaces under the pointer, and a model dropped
from the Assets panel rests where it was dropped. An entity added or deleted
is one undo step for its whole tree: deleting a parent used to bring back only
the parent on undo (`editor_undo_test`).

## Links (WO-126)
A kit component's entity field ("this key opens that door") shows its
target's name in the inspector, both front ends; a hierarchy row dropped on
it sets it, Clear empties it, each one undo step (`core/entity_link.h`). The
reference is saved by the target's stable id, so it holds through save and
load; Duplicate and prefabs point one inside the copied tree at the copy and
keep one outside (`editor_link_test`, and the drop in
`editor_libgui_panels_test`). A kit's components appear once it has run in a
Play. RigidBody's Sensor box makes a trigger volume.

## Prefabs (WO-126)
`core/prefab_tools.h` runs the commands, which the Edit menu lists:
- Create Prefab: the selection's tree becomes `assets/prefabs/<name>.prefab`
  and an instance of it.
- Apply to Prefab: the selected instance's edits are written to its file, then
  every instance is rebuilt from it, keeping its own fields.
- Revert to Prefab: the instance goes back to its file, keeping its place and
  name.

A prefab is placed by dropping it from Assets onto the Scene View, or by
opening it, as one undo step. An instance is rebuilt by saving its tree,
collapsing that against the old file and expanding it against the new one.
Its ids survive, so the undo stack still names them. The format is
`assets/prefab.h`.

## Navigation (WO-125)
Edit > Bake Navigation (and the inspector's Bake) bakes the scene's static
bodies into a `NavMesh` on an entity named "Navigation", made by the first
bake, one undo step (`core/nav_tools.h`; what counts: `runtime/nav_bake.h`).
The mesh is saved and cooked with the scene and loaded when Play starts.
While that entity is selected the Scene View draws the mesh's edges: blue, or
orange when stale (a static body or the agent changed since; moving a
dynamic body does not). Nothing rebakes by itself (`editor_nav_test`).

## Play Mode
Play calls `m_rt.startSimulation(SimMode::Snapshot)` — the runtime snapshots
the editor world and simulates a fresh copy (`m_rt.simWorld()`). Per frame
while Playing (not Paused) the editor calls `m_rt.tickSimulation(dt)`, which
runs the plugin phases in order (script intent lands in the same physics
step — no input-latency frame). Stop calls `m_rt.stopSimulation()`; the
editor world is untouched. Pause is purely "don't call tickSimulation".

Play from Here and Play from Selection (the Play menu, WO-126) set a play
start before Play (`EngineRuntime::setPlayStart`): the camera's eye and the
way it looks, or the selected entity's place facing its -Z, with that
entity's copy in the snapshot. The game reads it (`engGetPlayStart`) and
decides; The Last Rotor puts its player there, and a chosen PlayerSpawn's own
yaw wins. Stop forgets it, and the camera and edited world are as they were
(`editor_play_from_test`).

### The Game View is the game's screen
The Game View shows the window project.json's `"window"` describes
(`core/game_screen.h`, `fitGameScreen`): a fullscreen game's screen is the
primary monitor, letterboxed into the panel at its shape; a fixed-size
window shows at its size, never scaled up; a resizable one fills the panel.
The target is made at the pixels the panel shows (`setGameViewSize`), apart
from the Scene View's. The game's screen UI (eng_ui.h) is built at the
screen's logical size and drawn over that picture
(`EngineRuntime::setGameScreen`), and while playing, the pointer inside the
picture and the keys the game has go to it, translated into the screen's
units (`routeGameInput`). The window's events are the editor's: GameUi never
takes them itself here (`setInputFromHost`), and a game's `engSetCursorCaptured`
is a wish the editor applies (captured in play, free over its menus); such a
game takes Esc for itself, and Stop is the Play menu's (Shift+Cmd/Ctrl+P).
Play brings the Game View to the front, Stop the Scene View (`showGameOnPlay`).

### Torn-off panels
A panel dragged out is an OS tool window whose tab bar is its title
(`libgui/tool_window_chrome.h`, `platwin::hideTitleBar`): the OS's buttons stay,
the tabs clear them (`libgui_dock_set_bar_insets`; on Windows, which loses them,
an × at the right); the bar's empty part dragged moves the window, double-clicked
zooms it; a tab dragged docks it where dropped. Linux keeps the OS title bar.

### Menus
One model (`core/editor_menus.h`, `platwin::Menu`) drawn twice: on macOS in the
real menu bar (`platform/native_menu_macos.mm`; keys stay the editor's), elsewhere
on the strip left of Chrome-style caption buttons (`libgui/menu_bar_view.h`).
Commands not built yet are disabled with a WIP badge. `editor_menus_test`,
`native_menu_test`.
Stop ends the game's UI.
`game_screen_test`, `game_view_ui_test`; a `--frames --play` run prints the
game screen and the UI frames shown.

### Measuring it
Editing, the editor draws only when something changes, so how often it draws
says nothing about its speed: the Stats panel shows the frame's work (its
cost, without waiting for the display) apart from the redraw rate. To time
the game in the editor: `editor_libgui <project> --frames 600 --play
[--window 1512x945]` starts Play after 30 frames and prints the average frame
work at the end. Profile in build-inst (Release, -g).

### The Play boundary (keep editor stuff out of play)
Two kinds of isolation, by construction:
- **World** — play runs on a *snapshot copy* (`simWorld()`), edited entirely
  separately from the editor world. Editor-world edits persist across Play;
  play-world changes are discarded on Stop. Nothing to police here.
- **Input / interaction** — this is the part that leaks if you're not careful.
  Rule: while playing, the *game* owns input and editor-authoring tools are
  inert. The predicate is `EditorState::playing()`. Enforced today:
  the mouse gate is skipped while the game locks the cursor (so ImGui's
  `WantCaptureMouse` can't eat clicks); the gizmo's tool commands and its edit
  (`core/transform_gizmo.h`, both editors) early-out. **Any new editor-authoring feature must gate on `playing()`** —
  that's the one check that keeps the boundary clean. (The Scene-View free
  camera is deliberately *not* gated: flying it during play is a debug view.)

## Invariants
- **Writes in place are declared** (WO-072). The gizmo, the Transform
  inspector, undo and the hierarchy's reparent write `Transform` through
  `get_mut`, and the material section may write `MeshRenderer`'s override;
  each marks it with `changes::markChanged<T>(e)`, so the retained render scene
  sees an edit. The inspector marks every frame it is shown, which reports one
  entity that may not have changed: the allowed direction.
- `EngineContext` is stack-only, one frame lifetime.
- `imguiNewFrame()` before any ImGui call; gizmo BeginFrame outside any
  Begin/End block.
- Editor camera reads input only when the Scene View is hovered (or during
  right-drag); ImGui keyboard/mouse capture gates gameplay input.
- Scene saves also cook the binary scene (keeps both formats in sync).

## Two consoles, because there are two audiences

`panels/console_panel.h` is the **Console** a game developer sees: their content,
their scripts, and any warning or error from anywhere. `panels/internal_console_panel.h`
is the **Internal Console** — subsystem targeting (Solo streams one subsystem at
every level and drops the rest to warnings/errors), per-category volume, and the
log ring's own health (occupancy, evicted, truncated). It is **off by default**
under View > Panels; a game developer should never have to know it exists.

They read the same ring; only the filter and the instrumentation differ.
`elog::visibleToGame` is the rule, and the asymmetry matters more than the split:
info-level chatter is an allowlist, but **warnings and errors from every category
always reach the game console**, so a subsystem nobody marked can never hide a
failure from the person whose build is broken.

This was a correction. The first version of the logger rewrite put the subsystem
grid inside the game console, which hands a game developer a diagnostic instrument
for somebody else's problem and buries theirs underneath it.
