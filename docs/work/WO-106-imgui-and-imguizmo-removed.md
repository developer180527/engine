---
status: plan
id: WO-106
title: ImGui and ImGuizmo removed — one editor UI
program: providers
priority: P2
size: S
state: done
depends: [WO-105]
touches:
  - CMakeLists.txt
  - src/editor/CMakeLists.txt
  - src/editor/imgui
  - src/editor/imgui_shortcuts.h
  - src/editor/panels
  - src/editor/info.md
  - src/runtime/scripting/engine_api.cpp
  - third_party/imgui
  - third_party/ImGuizmo
source: owner, 2026-12-02; follows WO-105
transition: true
claimed: 2026-12-12
owner: claude
done: 2026-12-12
evidence: audit UI-03; editor_smoke and editor_libgui_panels_test on libgui alone; the full suite without third_party/imgui
---
## Why
After WO-105 the ImGui panels are a second copy of the editor. Every panel change would have to be made twice or the two would drift, and the copy that is not the default is the one that drifts.

## Done when
- [x] libgui has been the editor's default for at least two weeks of commits with no parity regression open, or the reason to delete earlier is written here. Earlier, the owner's call (2026-12-12): libgui the default since 2026-12-08, every panel at parity (WO-105), no parity regression open; a second editor kept is the drift this order exists to end
- [x] `src/editor/imgui/`, the ImGui panel code, `imgui_shortcuts.h`, `third_party/imgui` and `third_party/ImGuizmo` are gone, and so are the `imgui` target and its include paths
- [x] the `engineUi*` facade has only the libgui backend
- [x] no file under `src/` or `modules/` includes ImGui, and an architecture-audit rule keeps it that way (UI-03, over src, include, modules, samples and tests)
- [x] `src/editor/info.md` describes the libgui editor and nothing else

## Contract
Nothing.

## Log
- 2026-12-12 ImGui removed: the 43 files only the ImGui editor reached (its main, EditorApp, the panels' ImGui halves, the gizmo, theme, hub, chrome, shortcuts, the bgfx and GLFW backends and their shaders), the imgui and ImGuizmo submodules, the `imgui` target, `ENGINE_EDITOR_UI` and `editor_imgui_shaders_test` (BUG-0107 re-pinned on libgui's shader check). The fonts moved to `src/editor/fonts/`. `build/editor` is libgui; with game UI off there is no editor. Audit UI-03 refuses ImGui under src, include, modules, samples and tests. Full suite green on macOS but the docs lane; editor_smoke passes.
