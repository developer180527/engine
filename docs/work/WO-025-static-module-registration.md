---
status: plan
id: WO-025
title: Static module registration for platforms without dlopen
program: providers
priority: P3
size: M
state: parked
parked-until: a console or iOS target is real
depends: [WO-008]
contracts: [kit-abi]
touches:
  - include/engine/game_module.h
  - src/runtime/module_loader.h
source: review 2026-09-29 P3
---
## Why
Consoles and iOS can't `dlopen`. A game can already avoid modules altogether by linking `engine::runtime` and registering `IEnginePlugin` classes with `engine.plugins().add(...)`. What is missing is a way to link a module written with `ENGINE_GAME_MODULE`, the form kits are written in, statically, so the same kit source ships on both kinds of platform.

## Done when
- [ ] `ENGINE_GAME_MODULE` has a static form with per-module symbol names plus a registration table
- [ ] the loader accepts either source; a test links two modules statically into one binary
- [ ] static-first (Unreal's monolithic builds, Godot's `entry_symbol`, Unity's `__Internal`; research 2026-12-08): each module exports one uniquely named entry; `dlopen` only finds that same entry; a desktop CI leg links a kit statically so the iOS path cannot rot

## Contract
Nothing: on a no-dlopen platform the loader finds zero dynamic modules and reports it once. It never fails silently.
