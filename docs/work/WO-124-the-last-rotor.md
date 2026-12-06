---
status: plan
id: WO-124
title: The Last Rotor — a first-person zombie escape, three levels to a helicopter, on the public C API alone
program: process
priority: P1
size: L
state: active
depends: [WO-067]
touches:
  - CMakeLists.txt
  - include/eng
source: the owner, 2026-12-05 (first person: a third-person character needs animation blending, not built yet)
---
## Why
The engine has never carried a game from start to finish. A real one is the only test of whether its API is enough, and it puts the backlog in the order a user would hit it. The player escapes an abandoned, overrun place to a base where uninfected survivors fly him out. Our own story, names and maps: a genre, not a copy of any game.

## Rules
- C++ (`samples/last_rotor/`) against `<eng/engine.h>` only, through a thin wrapper of the game's own (`eng.hpp`). What the API lacks is added to the C API (and so reaches Lua), never reached around; `src/` is never included.
- Gameplay runs as `eng` systems in FIXED_UPDATE; UI per frame.
- Every friction (a missing call, an unclear refusal, a slow path, a doc that was wrong) becomes a FIXED row, a box here, or an order of its own, listed in the log below.
- Art and sound are CC0, committed with `assets/LICENSES.md`, about 20 MB in all; each download is approved by the owner first.

## Done when
- [ ] **Grey box, no downloads:** a first-person controller (move, look, jump, sprint), a hitscan weapon with ammo and reload, zombies that path to the player (nav) and attack, health and death
- [ ] **Puzzle and exit:** keys open locked doors, one escape route found by a puzzle; the level's exit unloads it and loads the next scene
- [ ] **UI:** HUD (health, ammo, objective), pause, game over and title screens on game UI; keyboard, mouse and gamepad
- [ ] **Three levels:** an abandoned town, a way through (sewers or woods), the base; at the base, survivors and the helicopter end the game
- [ ] **Art and sound:** models, textures and sounds swapped in; zombies switch clips (walk, attack, die) with no blending; the game's own theme for its UI (built here, or handed to libgui as an order, with the reason)
- [ ] **Shipped:** `engine_build` packages it, and the package runs from a folder outside the repository
- [ ] **Kept honest:** a headless test plays a scripted run (spawn, shoot a zombie, open a door, load the next level) on every CI leg

## Contract
Nothing: a sample, not a contract; it holds the C API to its own.

## Not in scope
Third person, animation blending and state machines, networking, a level editor. Each is its own order when the game asks for it.

## Log
