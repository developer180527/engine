---
status: plan
id: WO-064
title: The keyboard snapshot is built from key events, not about 315 key polls a frame
program: providers
priority: P2
size: S
state: todo
depends: []
contracts: [input-source]
touches:
  - src/runtime/platform/window_ops_sdl3.cpp
  - src/runtime/platform/window_ops.h
source: review 2026-10-07, item 7
---
## Why
`pollKeyboard` translates and reads every key the engine defines, every frame, to build the keyboard snapshot. Measured on the GLFW backend (removed by WO-103) it was about 315 key polls a frame, about 10 % of the main thread with no camera rendering; SDL3's version walks the same key list through its scancode table.

SDL3 already delivers key events. Building the snapshot from them costs nothing on a frame with no key change. It also fixes a correctness gap polling has: a key pressed and released between two polls is never seen.

## Done when
- [ ] the SDL3 backend keeps the key state from its key events; nothing iterates over every key per frame
- [ ] a press and release inside one frame reaches the snapshot as a press (a test feeds two events between frames and sees it)
- [ ] the snapshot is identical to the polled one on ordinary input, checked by the existing input tests
- [ ] focus loss clears held keys (a key released while the window is unfocused is not stuck down)
- [ ] main-thread time for input measured before and after

## Contract
Nothing: `pollKeyboard`'s output is unchanged for callers. The headless platform still reports no keys down.
