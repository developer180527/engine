---
status: plan
id: WO-137
title: Editor tools for plugins — their own windows, menus, inspectors and gizmos on libgui, and assets and entities made with undo
program: providers
priority: P2
size: L
state: parked
depends: [WO-105, WO-142, WO-144]
touches:
  - include/eng/
  - src/editor/libgui/panels/plugin_view.h
  - src/editor/
source: owner 2026-12-08 ("how a plugin would create windows and GUI, then create assets or load them into a scene")
parked-until: the first public 1.0, after 3 to 5 shipped games (DR-0046)
---
## Why
A plugin's editor UI today is `onEditorUI` on the old kit table: five widgets (text, button, slider, checkbox, separator) in one window the editor makes for it. A house generator needs its own windows, a menu entry, a panel per component, handles in the viewport, and a way to write meshes and prefabs into the project and place them in the open scene, undoably. WO-123 deletes `engine_api.h`, which holds today's facade, so this lands first.

## Done when
- [ ] **`eng_editor.h`**, present only in the editor: `engGetProc` returns NULL for its functions in a player, so an editor module cannot load in a shipped game (DR-0032), and its absence is not an error
- [ ] **Windows:** a module registers dockable windows and builds them with libgui's C API, as game UI does (`eng_ui.h`); they save in the layout like the editor's own
- [ ] **Hooks:** menu items and shortcuts; an inspector section for a component it owns; viewport overlays and gizmos; actions on an asset's context menu
- [ ] **Assets:** write a mesh, texture or prefab into the project as a source asset (assetlib gives it its UUID; the cooker cooks it like any other), and re-generate it in place, keeping its UUID so scenes that use it follow
- [ ] **Scene:** create, change and delete entities in the open scene inside one undo step; what a tool places is **authored** (saved, with a stable id, like a hand-placed entity), which is WO-142's rule, not a generated entity that is rebuilt every run and never saved
- [ ] re-generating replaces what the tool placed before (found by the ids it recorded), not a second copy; asset references survive a cache wipe because identity is in the sidecar (WO-144)
- [ ] **Out of process:** a generator that may crash runs as an add-on (`addon_protocol.h`), its result applied as one undo step
- [ ] **Proof:** a house generator sample: a window with parameters, "Generate" writes meshes and a prefab and places it; undo removes all of it; the built game contains the house and none of the generator

## Not in scope
Live link from an external tool (`tool-ecosystem.md` §10). Node graphs.
