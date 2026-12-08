---
status: as-built
tier: working
verified: 2026-12-08
parses-external-input: true
covers:
  - src/project/
tests:
  - tests/providers_test.cpp
  - tests/provider_resolve_test.cpp
  - tests/stress_physics.cpp
---
# Project

## Purpose
Project management (engine_core — shared by the editor hub, the
engine_project CLI, and SDK users): what a project IS on disk, creating new
ones, and the user-level list of known projects.

## Canonical layout (v2)
```
MyGame/
├── project.json      version 2, name, engine, assetRoot, lastScene, template
├── assets/           THE content root (scenes/ + scripts/autorun/ inside)
├── .cache/           generated (registry.db, cooked) — gitignored
└── .gitignore
```
v1 layouts (scenes/ + scripts/ at the project root, like the engine repo
itself) keep working — loaders fall back, nothing migrates in place.

## Contents
- **`project_context.h`** — loads/saves `project.json`; `autoDetect()`
  prefers the last-opened project; `load(root)` is the explicit form. Opened
  at `EngineRuntime::init` or later via `openProject` (editor hub flow).
  Its `"providers"` block names one provider per kind (`physics`, `scripting`,
  `audio`, `renderer`), as a name or per target (WO-086). It is kept as written
  (`Providers::raw`) and saved back unchanged; the runtime resolves it for the
  machine it runs on. Its `"window"` block (`mode`, `width`, `height`,
  `resizable`, `userModeChange`) is the game's window: what
  `engGetProjectWindowDesc` hands a game to open, and the screen the editor's
  Game View shows. Written back only when the project has one.
- **`provider_resolve.h/.cpp`**: `provsel::resolve`, the one function that
  picks a provider per kind for a target (platform + flavour) or refuses by
  name. `engine_build` runs it from the manifests in the source tree, a
  development runtime from what CMake compiled in. Pure: no engine headers.
  Tested by `tests/provider_resolve_test.cpp`, one case per check.
- **`project_scaffold.h/.cpp`** — `project::create(dir, name, template)`
  generates the structure. Templates: "basic3d" (camera + sun + cube scene),
  "empty".
- **`known_projects.h`** — the hub's project list at `~/.engine/projects.json`
  (name, path, lastOpened). Merges the legacy `last_project.txt` on load.

## Hostile project.json (BUG-0118)
`version` and `graphics.shadowResolution` are read as doubles and range-checked
before they become integers: `1e30` and `1e20` were undefined conversions, and
`shadowResolution: -1` wrapped to 8192. It is now clamped to 256..8192 as the
comment there always said. A parse error, or a key of the wrong type, is now
logged with the file and the reason. The rest of the file is still ignored
rather than refused; refusing it is WO-107.
