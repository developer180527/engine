---
status: plan
id: WO-137
title: Editor tools for plugins — their own windows, menus, inspectors and gizmos on libgui, and assets and entities made with undo
program: providers
priority: P2
size: L
state: active
claimed: 2026-12-17
owner: claude
depends: []
touches: [include/eng_editor/eng_editor.h, src/capi/eng_capi.cpp, src/project/project_context.h, src/tools/engine_build.cpp, src/editor/]
source: owner 2026-12-08 ("how a plugin would create windows and GUI, then create assets or load them into a scene"); unparked as internal tooling 2026-12-17 (DR-0048)
---
## Why
A plugin's editor UI today is `onEditorUI` on the old kit table: five widgets (text, button, slider, checkbox, separator) in one window the editor makes for it. A house generator needs its own windows, a menu entry, a panel per component, handles in the viewport, and a way to write meshes and prefabs into the project and place them in the open scene, undoably. WO-123 deletes `engine_api.h`, which holds today's facade, so this lands first.

## Done when
- [x] **`eng_editor.h`**, present only in the editor: `engGetProc` returns NULL for its functions in a player, so an editor module cannot load in a shipped game (DR-0032), and its absence is not an error
- [x] **Windows:** a module registers dockable windows and builds them with libgui's C API, as game UI does (`eng_ui.h`); they save in the layout like the editor's own
- [ ] **Hooks:** menu items and shortcuts; an inspector section for a component it owns; viewport overlays and gizmos; actions on an asset's context menu
- [ ] **Assets** (needs WO-144): write a mesh, texture or prefab into the project as a source asset (assetlib gives it its UUID; the cooker cooks it like any other), and re-generate it in place, keeping its UUID so scenes that use it follow
- [ ] **Scene** (needs WO-142): create, change and delete entities in the open scene inside one undo step; what a tool places is **authored** (saved, with a stable id, like a hand-placed entity), which is WO-142's rule, not a generated entity that is rebuilt every run and never saved
- [ ] re-generating replaces what the tool placed before (found by the ids it recorded), not a second copy; asset references survive a cache wipe because identity is in the sidecar (WO-144)
- [ ] **Out of process:** a generator that may crash runs as an add-on (`addon_protocol.h`), its result applied as one undo step
- [ ] **Proof:** a house generator sample: a window with parameters, "Generate" writes meshes and a prefab and places it; undo removes all of it; the built game contains the house and none of the generator

## Not in scope
Live link from an external tool (`tool-ecosystem.md` §10). Node graphs.

## Log
- 2026-12-17 slice 1, windows and Tools items. `include/eng_editor/eng_editor.h` (outside `include/eng/`, so not in the game's API, Lua or exports), a client loader as `eng_libgui_client.h`; a kit's `"editor"` in `project.json`, loaded at the project's open by `editor/core/editor_modules.h`, which answers `engEditor*` through `engGetProc` (`engInternalExtraProcs`); none in a player, and `engine_build` drops `"editor"`. Windows are dock tabs saved in the layout; items end the Tools menu. Tests: `editor_modules_test` (a C part: listed, drawn on a real libgui Ui through its stubs, item run, refusals, missing and wrong libraries named), `editor_smoke` (Tools item, tab, layout). Not yet: shortcuts, inspector sections, gizmos, asset actions, reload.
