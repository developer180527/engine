---
status: plan
id: WO-124
title: The Last Rotor — a first-person zombie escape, three levels to a helicopter, on the public C API alone
program: process
priority: P1
size: L
state: active
claimed: 2026-12-06
owner: developer180527
depends: [WO-067]
touches: [include/eng/eng.hpp, include/eng/eng_anim.h, include/eng/eng_assets.h, include/eng/eng_audio.h, include/eng/eng_base.h, include/eng/eng_client.h, include/eng/eng_components.h, include/eng/eng_engine.h, include/eng/eng_input.h, include/eng/eng_nav.h, include/eng/eng_physics.h, include/eng/eng_ui.h, include/eng/eng_world.h, samples/last_rotor, src/physics/jolt_provider.cpp, src/runtime/input/input_manager.cpp]   # narrowed 2026-12-10 by the owner: not eng_renderer.h (it was WO-145's, removed by DR-0046)
source: the owner, 2026-12-05 (first person: a third-person character needs animation blending, not built yet)
---
## Why
The engine has never carried a game from start to finish. A real one is the only test of whether its API is enough, and it puts the backlog in the order a user would hit it. The player escapes an abandoned, overrun place to a base where uninfected survivors fly him out. Our own story, names and maps: a genre, not a copy of any game.

## Rules
- C++ (`samples/last_rotor/`) against `<eng/engine.h>` only, through the engine's C++ wrapper (`<eng/eng.hpp>`). What the API lacks is added to the C API (and so reaches Lua), never reached around; `src/` is never included.
- Gameplay runs as `eng` systems in FIXED_UPDATE; UI per frame.
- Every friction (a missing call, an unclear refusal, a slow path, a doc that was wrong) becomes a FIXED row, a box here, or an order of its own, listed in the log below.
- Art and sound are CC0, committed with `assets/LICENSES.md`, about 20 MB in all; each download is approved by the owner first.

## Done when
- [x] **Grey box, no downloads:** a first-person controller (move, look, jump, sprint), a hitscan weapon with ammo and reload, zombies that path to the player (nav) and attack, health and death
- [ ] **Puzzle and exit:** keys open locked doors, one escape route found by a puzzle; the level's exit unloads it and loads the next scene
- [ ] **UI:** HUD (health, ammo, objective), pause, game over and title screens on game UI; keyboard, mouse and gamepad
- [ ] **Three levels:** an abandoned town, a way through (sewers or woods), the base; at the base, survivors and the helicopter end the game
- [ ] **Art and sound:** models, textures and sounds swapped in; zombies switch clips (walk, attack, die) with no blending; the game's own theme for its UI (built here, or handed to libgui as an order, with the reason)
- [ ] **Shipped:** `title.jpg` is replaced (it is a copyrighted placeholder, `assets/LICENSES.md`); `engine_build` packages it, and the package runs from a folder outside the repository
- [ ] **Kept honest:** a headless test plays a scripted run (spawn, shoot a zombie, open a door, load the next level) on every CI leg

## Contract
Nothing: a sample, not a contract; it holds the C API to its own.

## Not in scope
Third person, animation blending and state machines, networking. Building areas in the editor is WO-126. Each is its own order when the game asks for it.

## Log
- 2026-12-06 grey box, part one (`sample_last_rotor`, code-first): a walled town square of primitives; the first-person controller (intents: look, Move, Jump, Sprint); a pistol (12 rounds, reload, raycast from the eye); zombies on capsules that see the player, chase straight at him and strike; health, death, Space to retry. `--autoplay --headless --frames N` runs a bot: 3 kills in 10 s. Still open in this box then: nav paths, the HUD (the window title stands in).
- Friction, fixed: BUG-0248 (no input actions without a project), BUG-0249 (rays and characters passed through characters).
- Friction, fixed 2026-12-06: `eng::Engine` takes `EngineOptions` (project, pacing) and has `openWindow` and `run(lambda)`; a body fits its mesh (`fit_to_mesh`, BUG-0250), primitives exist headless; a child's Transform is documented as parent-relative; headless `engStep` paces to the simulation (BUG-0251).
- Friction, fixed 2026-12-06: `engCreateMaterial` makes a standard material from a colour, roughness and metallic, with no project and no simulation, headless too; `engUnloadMaterial` releases it without a simulation. The grey box is coloured with it (asphalt, brick, plaster, rust, wood, sick skin, rags, glowing bulbs).
- Review 2026-12-06: `engUnloadMaterial` could free a UI panel's or a model's material, whose slot the next `engCreateMaterial` then shared (BUG-0252); `eng::Engine::run` did not compile with a named lambda (BUG-0253).
- 2026-12-06 kept honest, part one: ctest `last_rotor_autoplay` (label unit, so every CI leg, sanitizers included) runs the bot headless for 600 fixed frames and fails unless the player ends alive with at least 2 killed (`--expect-kills`); 3 on an M4 Pro, the second by 2 s. The box stays open until the run also opens a door and loads the next level, which do not exist yet.
- 2026-12-06 grey box, nav: the town square's mesh is baked by `engNavBuild` after it is built, and the zombies walk its paths. Nothing had ever baked a mesh (BUG-0254); baking belongs to WO-125. The grey box is done; the HUD is the UI box's.
- 2026-12-06 UI, part one (`ui.cpp`, libgui through `eng_ui.h`): a title (Play, Quit) over the paused square, the HUD (objective, kills, health bar, ammunition, crosshair), a pause menu on Escape (Resume, Quit to title, Quit game) and a game over (Try again, Quit to title). Each is built only when what it shows changed or libgui asks. Keyboard and mouse; the menus take Tab and Enter. Without game UI (headless, or a build without it) the game plays as before. The paint callbacks are handed their own copy of their text, since libgui paints after the builder returns.
- Friction, fixed 2026-12-06: a game could not pause its simulation; `engSetSimulationPaused` stops the steps while frames, per-frame systems and the UI go on, and nothing pressed or moved in a pause reaches the step after (`eng_play_test`, `eng_input_test`). It is not in Lua: a script runs only in steps, so a paused one could never resume.
- Friction, open: the engine reads no gamepad, so the menus' gamepad path (`engUiPushNav`) has nothing to feed it. The UI box stays open for it.
- Friction, open: a code-first program has no "world started" moment, so intents are declared on the first step.
- 2026-12-06 UI, part two: the title, pause and game over redone as a shipped game's screens. Tracked capitals, an amber accent rule, menus that move with W/S, the arrows or the mouse, key hints, and fades over the live square instead of flat panels. The HUD's health has ten segments that turn amber then red, with red at the screen's edges on a hit and at low health. The ammunition shows its magazine as pips, with a reload bar. The title looks down the street from its own camera. The night was retuned so the town reads under the menu: a moon from behind the player, a navy sky, darker plaster, brighter lamps on posts.
- Friction, fixed 2026-12-06: the title camera faced west when its maths said east. The renderer drew every rotation mirrored from physics (BUG-0255), so the player also spawned facing the west wall while the gun fired east. Seven of the town's eight houses, three of its four walls and all but one zombie were never drawn: an instanced run drew its first object only (BUG-0256).
- 2026-12-06 the title stands over a picture (an abandoned room, `assets/title.jpg`), cover-fit under the fades; the death screen says GAME OVER.
- Friction, fixed 2026-12-06: a game could not show a picture in its UI. libgui draws user textures, but nothing made one. `engUiCreateImage` / `engUiDestroyImage` take decoded RGBA8 (the game decodes; the runtime reads only cooked files).
- 2026-12-06 `title.jpg` is a copyrighted photograph (Bertrand Carrière / Agence VU), kept as a development placeholder until the owner finds a free one. `assets/LICENSES.md` says so, and the Shipped box needs it replaced. Building the game's areas in the editor instead of in code is WO-126.
- 2026-12-06 profiled in Instruments while the owner played (Release -O3 -g). Title, pause and game over cost 14 % of a core redrawing one picture; play 23 %, a quarter of it job workers spinning for a seven-body physics step; 4 % making Metal buffers for each frame's transient vertices. Fixed: a program's frame is drawn only for a reason (`runtime/still_frame.h`; idle screens about 1 %), physics under 64 active bodies steps inline (a bot run's CPU 1.10 s to 0.06 s), and bgfx stages transient uploads through its scratch ring (`bgfx__mtl-transient-upload-scratch.patch`). Re-profile pending.
- Friction, fixed 2026-12-06: on a default (SDL3) build the player could not move. The C API never installed SDL3's window input (BUG-0260), and a script reading a one-axis action saw 0 (BUG-0261).
- 2026-12-06 re-profiled after the fixes: title 14 % to 0.6 %, pause 14 % to 0.5 %, play 24 % to 17 %, no job workers or per-frame Metal buffers left. The game over still cost 5 %: the zombies stop when the player dies, but the simulation ran, so one picture was redrawn. It pauses now, like the pause menu. Play draws 120 frames a second on the owner's 120 Hz display, uncapped.
- 2026-12-06 the frame's Metal work, counted: 3 render passes (shadow map, HDR scene, tone-map with the UI), a blit pass and 2 command buffers. The blit (transient uploads) is gone: each transient buffer has a copy per frame in flight, written directly. The second command buffer (present only) is gone: the frame's own presents. Frames are presented at the end of their own render (one frame less latency), so the still-frame check's settling frame is gone too. The 3 passes each do work no other can. The owner's rule: no frame cap; cut the cost per frame.
- 2026-12-07 the per-draw cost measured instead of guessed: 23 draws a frame (instancing already merges the props), about 0.4 % of a core. Cut instead: the transform-authority watcher is compiled out of release (five sweeps a tick, 0.26 %); bx sorts fewer than 65 keys by insertion (bgfx's draw sort, 0.14 %); physics caches its two write-back queries (12 % of its step was building them); and a character standing still skips its Jolt update while nothing could disturb it (60 % of the step was idle zombies).
- 2026-12-07 physics follows the world from its change streams instead of scanning every body and character each step (spawns, despawns, retried refusals, kinematic targets, headings; `physics_runtime_sync_test`), and Jolt's update is not run while no body is awake and nothing was edited. It still runs once after the last body falls asleep: Jolt reports the ended contacts in the update after, and `physics_capacity_test` caught the skip that missed them.
