---
status: plan
id: WO-067
title: Game UI (HUD, menus, cockpit panels) on libgui, never on editor code
program: providers
priority: P3
size: L
state: active
depends: [WO-104]
contracts: [game-ui]
touches:
  - CMakeLists.txt
  - include/eng/eng_ui.h
  - src/runtime/ui
  - samples/hud_game
source: review 2026-11-06 (should libgui also draw the in-game HUD)
---
## Why
A game needs UI: a HUD, menus, and for something like the Apollo LM, panels on surfaces in the 3D world. libgui (the owner's Rust UI core with a C ABI, `../libgui`) already fits a game's constraints. It owns no window, GPU, clock or threads; it builds for wasm32, iOS and Android; it can be driven by a gamepad (`UiAction`); and it sleeps when nothing moves. One UI library for the editor and the game is simpler than two, provided a game never reaches editor code. Today libgui exists in the engine only as `experiments/libgui_sandbox`, off by default, and the editor is ImGui.

## Done when
- [x] a `game-ui` contract in `docs/contracts/` names what a game sees: begin/end frame, input routed from the window, output drawn as a view layer (into a texture is step 3b). It is three `eng` functions (`include/eng/eng_ui.h`), not an `engine.ui.v1` service: the C API has no service lookup
- [ ] libgui builds as part of the engine (cargo through CMake) on every CI leg, behind an option, with the toolchain cost recorded — **WO-104 does this for editor builds**; what is left here is the same for a runtime-only build that a game ships
- [x] a HUD in one sample: health, crosshair and a pause menu, driven by keyboard, mouse and gamepad — `samples/hud_game/`, tested by `game_ui_test` and `eng_ui_test`. The engine reads no gamepad yet (input_manager TODO #13), so a pad reaches the menu through `engUiPushNav`
- [ ] UI drawn into a texture that a scene uses (one world-space panel), with input reaching it through a ray from the camera
- [x] an idle HUD costs nothing measurable: a still HUD built only when `engUiNeedsFrame` (or its own numbers) says so is not rebuilt; the last frame is drawn again. Measured in `game_ui_test`, not `empty_game_budget_test`: that test is headless, and a headless engine has no UI. 600 idle frames: 0 built, 600 shown, 0.05 µs each against 1.07 µs built (M4 Pro). The draw remains each frame, because the scene under it is redrawn
- [x] an audit rule: no file a game links includes `src/editor/` or editor-only libgui widgets (docking) — `UI-01` in `scripts/engine_audit.py`, with LAYER-02 for `src/`
- [ ] a game theme (image-skinned widgets, the game's fonts) is either built here or recorded as a libgui work order, with the reason
- [ ] **Rust on every platform a game ships to:** libgui is Rust, so game UI makes every port need a Rust toolchain for that target. Desktop, iOS, Android and wasm are covered; consoles are not public (Rust for them exists only under the platform holders' agreements, and lags). This order records which console targets are wanted and whether Rust is confirmed there; where it is not, game UI on that platform has a named fallback (a C/C++ implementation of `engine.ui.v1`), so the contract never depends on the language

## Contract
Nothing: without game UI (headless, or built without it) `engUiBeginFrame` returns `ENG_ERROR_UNSUPPORTED` by name and `ui` is NULL; a game shows no UI. See `docs/contracts/game-ui.md`.

## Steps
1. The contract, written against `docs/plans/engine-api.md`.
2. libgui in the build, done by WO-104 for the editor; the renderer it moves into the repository serves the game's UI too, or is shared with it.
3. Screen-space HUD, then UI into a texture, then world-space input.
4. Idle cost and the audit rule.

## Progress (2026-12-05, steps 1–3a)
- libgui's bgfx renderer moved from `src/editor/libgui/` to `src/render/ui/`, built for the editor or game UI. `ENGINE_WITH_GAME_UI` (ON; OFF when `ENGINE_WITH_RUST` is) puts it in the runtime; the server runtime never has it.
- Toolchain cost: a clean `cargo build --release` of `libgui_c` is 9.9 s wall, 39 s CPU (M4 Pro, cargo 1.99.1, crates cached); the static library is 25 MB before linking. The bundled font, embedded at build time, adds 876 KB. The size a game's binary grows by is not measured yet.
- CI: editor-OFF legs now build libgui too, so they need cargo; the CLI leg (`ENGINE_WITH_RUST=OFF`) has no game UI. The "every CI leg" box stays open until a CI run shows it.
- Gaps found: libgui's C ABI has no `push_action` or focus policy (a libgui work order), so the engine uses the Windows/Linux keymap on every OS — on the mac one, buttons are not Tab stops; UI on an HDR linear backbuffer would be drawn wrong; offscreen renderers draw no UI; no Lua binding; dylib kits cannot call libgui directly; a static HUD is rebuilt and drawn every frame (step 4).

## Progress (2026-12-05, step 4)
- `engUiNeedsFrame` and the kept frame: an engine frame with none built draws the last one from libgui's mesh, which is valid until the next begin. Window input is kept for the next frame built, not dropped.
- The measurement says libgui was never the cost: this HUD builds in about 1 µs. What a still HUD still costs every frame is the renderer copying its mesh into a transient buffer and drawing it. Keeping it in a persistent buffer would save the copy and is not done: not measured to matter.
- The sample builds when the shown health (whole points) or the menu changes, or libgui asks: a few frames a second while health drains, none while paused and still.

## Not in scope
- Moving the editor from ImGui to libgui. That is WO-105 and does not block this.
- Accessibility (screen readers). It is on libgui's own roadmap and blocks shipping to consumers, so it is recorded here as a known gap.
- A designer-facing layout file format.
