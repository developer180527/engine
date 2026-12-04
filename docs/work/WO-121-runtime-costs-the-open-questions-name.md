---
status: plan
id: WO-121
title: The runtime's known costs, measured and cut — kit load, the HID lock, world matrices
program: providers
priority: P3
size: M
state: todo
depends: []
touches:
  - src/runtime/kit_host.h
  - modules/hid/src/hid_iohid.cpp
  - modules/hid/src/hid_sdl3.cpp
  - src/core/transform_utils.h
source: external review, 2026-12-04 (5.1–5.3); open-questions.md, Runtime
---
## Why
Three costs that were open questions, raised again in review. Loading a kit takes about a second, most of it in the OS's loader (measured 2026-08-05), paid at every Play in the editor. `devMu` is contended between HID reports and hotplug. World matrices are not cached: each request walks up to 256 parents.

## Done when
- [ ] **Kit load:** measured again, split into the loader, static constructors and the engine's own work, on macOS and Linux. Whatever is the engine's is cut. If the loader dominates, the editor loads kits once per session and only reloads the ones that changed.
- [ ] **HID lock:** a report never waits on hotplug. The device list is swapped, not locked (a copy-on-write list), with a stress test of reports during hotplug under TSan.
- [ ] **World matrices:** cached per step and invalidated when a parent moves, measured on a 256-deep chain and a wide scene, with no change to what any test sees.

## Log
