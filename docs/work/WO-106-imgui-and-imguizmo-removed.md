---
status: plan
id: WO-106
title: ImGui and ImGuizmo removed — one editor UI
program: providers
priority: P2
size: S
state: todo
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
---
## Why
After WO-105 the ImGui panels are a second copy of the editor. Every panel change would have to be made twice or the two would drift, and the copy that is not the default is the one that drifts.

## Done when
- [ ] libgui has been the editor's default for at least two weeks of commits with no parity regression open, or the reason to delete earlier is written here
- [ ] `src/editor/imgui/`, the ImGui panel code, `imgui_shortcuts.h`, `third_party/imgui` and `third_party/ImGuizmo` are gone, and so are the `imgui` target and its include paths
- [ ] the `engineUi*` facade has only the libgui backend
- [ ] no file under `src/` or `modules/` includes ImGui, and an architecture-audit rule keeps it that way
- [ ] `src/editor/info.md` describes the libgui editor and nothing else

## Contract
Nothing.
