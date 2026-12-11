---
status: decided
id: DR-0046
title: The engine is internal until shipped games prove it; one boundary, one transition at a time
date: 2026-12-11
source:
  - docs/process/roadmap.md
---

## Decided
The owner, 2026-12-11:

1. **Internal until proven.** No API is promised to anyone outside until 3 to 5 games of different kinds have shipped
   on the engine, each stressing a different part (the Last Rotor, WO-124, first). The C API stays the one boundary
   games and tools use, at 0.x: it changes when a game shows it is wrong. DR-0041's promise starts at the first public
   1.0, after those games; DR-0028's other languages and the plugin ecosystem wait with it.
2. **One boundary now.** The kit ABI (`include/engine/engine_api.h`, `engine_api_table.h`) and the C++ SDK header
   (`include/engine/engine.h`) go, their users moved onto the C API, no shims. Their frozen groups protect modules
   built elsewhere, and the only ones are the owner's own kits, which the owner rewrites; draw-submit goes with them
   (WO-123, WO-156).
3. **One transition at a time.** An order that replaces one way of doing something with another is `transition: true`;
   one is active, and the next starts when the last has deleted its old path (the board refuses two). The order: the
   libgui editor, ImGui removed (WO-105, WO-106); the renderer behind the contract alone, `IRenderer` removed
   (WO-099); one boundary (WO-123, WO-156); one OS layer (WO-021).
4. **One renderer until a game needs another.** The renderer contract (DR-0039) is the stable seam for swapping
   renderers during development, not an ABI offered outside. forward-bgfx is the renderer; wgpu and librhi leave the
   default build and their orders are parked. A shipped game links one provider of each kind, statically, and no other
   (WO-066).
5. **One OS layer.** The engine's code and its providers reach the OS through `engine::os` (`src/core/os/`); a
   provider gets OS services from the host's table. A vendored library keeps its own OS code, hooked where it allows
   (allocators, threads, logging) (WO-021).
6. **No asset authoring.** The engine and the editor import files made in other programs, cook them, let them be
   tuned, and run them in a debug game. No modelling, painting, sculpting or sound design; processing at cook time
   (LOD, compression) is cooking.
7. **Games decide.** What a shipped game needs comes first; a subsystem no game needs stays at its tier.

## Rejected
- A public API and SDK first, then games: the promise would be made before anything showed it holds.
- The kit ABI kept frozen with no outside user: its rules cost every change and protect nobody.
- Three renderers judged against each other now (WO-145, removed): three times the renderer work, before one game has shipped
  on one.

## Why
A solo developer and agents could not hold four transitions and 24 subsystems at once: each half-finished move doubled
the cost of every change near it. Games are the proof; a promise before them ships what nobody has used.

## What would reverse it
The games shipping. A public 1.0 is then a new decision, and DR-0041 applies from it.
