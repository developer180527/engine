---
status: plan
id: WO-136
title: A plugin is one folder with a manifest — runtime, editor and developer parts, prebuilt or source; linked into the shipped game, its editor part never shipped, its version locked
program: providers
priority: P2
size: L
state: parked
depends: [WO-025, WO-141]
touches:
  - src/project/project_context.h
  - src/tools/engine_build.cpp
  - src/tools/packaging/
  - include/engine/game_module.h
  - include/eng/eng_module.h
  - docs/architecture/extension-model.md
  - docs/process/decisions/DR-0032-dev-machinery-is-absent-from-shipped-games.md
source: owner 2026-12-08 ("make it properly shippable to a game"; "keep runtime code + assets separate from dev-time code + assets"); research 2026-12-08 (Unreal's .uplugin module types and loading phases, and Fab rebuilding source per engine version; Unity's Runtime/Editor assemblies and Samples~; Godot's per-platform library map and editor tag; O3DE's engine_api_dependencies; Blender's platforms, bundled wheels and declared permissions; VS Code's declared contributions and lazy activation)
parked-until: the first public 1.0, after 3 to 5 shipped games (DR-0046)
---
## Why
A kit today is a path to a built binary in `project.json`, the Last Rotor's pointing into the engine's own build tree (`../../../build/kits/last_rotor_kit.so`). `engine_build` builds it as a target of the engine's tree or guesses its source two folders above that path. Found 2026-12-08:
1. **Shipped games open kits with `dlopen`**, while DR-0032 lists runtime module loading among what a shipped game does not contain. One of them is wrong.
2. **The editor half ships.** `ENGINE_GAME_MODULE` forwards `onEditorUI` from the same module (`game_module.h`), so a kit's editor code is in the game's binary. Unreal, Unity and Godot all keep it in a separate module.
3. **No manifest:** a free-form version string, no dependencies, no platforms, no place for a plugin's content, nothing that tells shipped content from editor-only content.
4. **No lock:** two machines can build different games from one `project.json`.
5. **No load order**, harmless while unknown components are kept (DR-0034), needed once one plugin's components are another's.
6. **Editor modules would load eagerly** once WO-137 lands, against the idle-cost directive.

Unreal cannot ship plugins prebuilt because its C++ boundary is not stable, so Fab rebuilds every plugin for every engine version. Ours is C (DR-0028): a plugin built once per platform runs on every engine that has the functions it uses (WO-141). That is the promise to make.

## Done when
**The folder and its manifest**
- [ ] `plugin.json`: name, semantic version, the plugins it depends on with version ranges, the renderer features it requires (WO-134), its declared permissions (network, files outside the project), each with a one-line reason (Blender's), shown at install
- [ ] **parts:** `runtime/`, `editor/` and `developer/` (development builds only, never shipped), each source or prebuilt per platform, mapped as Godot's `[libraries]` is (`macos-arm64`, `linux-x64`, `windows-x64`, `ios-arm64`), most specific first; a part lists the platforms it allows
- [ ] **content:** `content/` (cooked with the game, only what its scenes reach) and `editor-content/` (icons, templates; never cooked); `samples/` imported on request, as Unity's `Samples~`
- [ ] **compatibility from use:** a prebuilt part carries the functions it uses (WO-141's record); install and load refuse a part whose functions this engine lacks, naming them; no engine-version range to guess
- [ ] **load order:** a plugin loads after the plugins it depends on, and every plugin before any scene is read

**In a project**
- [ ] `engine_project plugin add|remove|list <path>` puts it under `<project>/plugins/<name>/` (copied or linked) and records it in `project.json`; no path into an engine's build tree remains in any sample
- [ ] `plugins.lock`, committed: each plugin's version, where it came from, and a hash of its folder; `engine_build` and the editor refuse a mismatch by name, so two machines build the same game

**Shipped**
- [ ] runtime parts are linked into the player (WO-025's static form); `dlopen` stays a development convenience over the same entry; DR-0032 and the shipping path agree, and the decision records how
- [ ] the editor part is its own module: `onEditorUI` leaves `ENGINE_GAME_MODULE`; the verify stage proves no editor or developer symbol in the shipped binaries and no `editor/`, `developer/` or `editor-content/` file in the package
- [ ] the same folder serves every platform, iOS included

**The editor**
- [ ] the manifest declares what the editor part contributes (menu items, windows, inspector sections, asset actions: the kinds WO-137 builds); the editor shows them from the manifest and loads the editor part on first use (VS Code's activation), so editor startup and idle cost do not grow with installed plugins, measured with ten plugins installed
- [ ] the plugin's content appears in the asset browser under `plugins/<name>/`

**Proof**
- [ ] a sample plugin (a spinning-prop kit with one shader, one texture and an editor panel), prebuilt for macOS, installed into an empty project, locked, built and run from outside the repository; the same plugin from source gives the same package

## Not in scope
A plugin store, downloads or signing. Plugins that replace providers (they are providers: `provider-manifest.md`). Enforcing permissions on in-process code (they are declared and shown; add-ons run out of process).
