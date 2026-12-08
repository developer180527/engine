---
status: plan
id: WO-136
title: A plugin is one folder — manifest, runtime part, editor part, content — installed into a project and shipped by engine_build without its editor half
program: providers
priority: P2
size: L
state: todo
depends: []
touches:
  - src/project/project_context.h
  - src/tools/engine_build.cpp
  - src/tools/packaging/
  - docs/architecture/extension-model.md
source: owner 2026-12-08 ("make it properly shippable to a game"; "keep runtime code + assets separate from dev-time code + assets")
---
## Why
A kit today is a path to a `.so` in `project.json`, and `engine_build` compiles each kit as a target of the engine's own tree. Nobody can hand a game a water plugin as one thing: there is no manifest, no versioning, no place for its shaders and textures, no prebuilt binaries, and nothing that keeps its editor tools out of the shipped game (DR-0032).

## Done when
- [ ] **Layout:** `plugin.json` (name, version, the `eng` API version built against, renderer features required (WO-134), platforms, other plugins it needs); `runtime/` (source or prebuilt per platform); `editor/` (an editor-only module, WO-137); `content/` (source assets, cooked with the game); `editor-content/` (icons, templates: never cooked)
- [ ] **Modules** (Unreal's `.uplugin`, research 2026-12-08): each part says its type, `runtime`, `editor` or `developer` (development builds only, never shipped); its load phase (a plugin whose components scenes hold loads before any scene is read); and the platforms it allows
- [ ] **Install:** `engine_project plugin add|remove|list <path>` copies or links it under `<project>/plugins/<name>/`, writes `project.json`, and refuses a version or API mismatch by name
- [ ] **Editor:** loads both parts; the plugin's content appears in the asset browser under `plugins/<name>/`
- [ ] **Ship:** `engine_build` compiles or picks the runtime part for the target, cooks only the content the game's scenes reach, and leaves `editor/` and `editor-content/` out; the verify stage proves it (no editor symbol in the shipped binaries, no editor file in the package)
- [ ] **iOS:** the runtime part links statically there (WO-025); the same plugin folder serves every platform; static linking is the normal path and loading a library at run time finds the same entry, so desktop never hides an iOS break
- [ ] **Proof:** a sample plugin (a spinning-prop kit with one shader and one texture, plus an editor panel) installed into an empty project, built for macOS, and run from outside the repository

## Not in scope
A plugin store or downloads. Signing plugins. Plugins that replace providers (they are providers: `provider-manifest.md`).
