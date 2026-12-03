---
status: decided
id: DR-0040
title: The display sets the frame timing; the engine's sleep only caps it and holds it
date: 2026-12-03
source:
  - src/runtime/docs/info.md
---

## Decided
Vsync sets the frame timing whenever it blocks. The engine's limiter
(`FramePacer`) sleeps only to hold the rate when vsync does not block, and to
apply a cap below the refresh. With no cap its limit is 2 % above the refresh,
so it does not compete with a vsync that works. With vsync on, a cap is the
refresh divided by a whole number; a cap within 0.2 % of such a rate is that
rate, because displays report 60.02 and 144.05 Hz (BUG-0120). Where the RHI has a display clock
(`docs/rhi/open-decisions.md` decision 8) it replaces the sleep.

When nothing is drawn, nothing is presented either: the last picture is cleared
(a few frames, one for each swap-chain buffer) and the limiter holds the rate.

Three window states:
- **focused**: the refresh, or the cap;
- **unfocused**: a separate cap. Games default to the focused rate; the editor
  drops to 10 fps while not playing and none of its windows has the focus;
- **unseen** (minimised, or fully covered where the OS says so): nothing is
  drawn. The engine waits for an event or the next simulation step; with no
  simulation, at most 0.1 s, so work other threads finish is still picked up
  (BUG-0121). A hidden
  window is not unseen, because it must be able to draw its first frame.

The editor draws only for a reason, and once a second without one. The
engine picks no rate of its own (owner, 2026-12-03). With vsync off
(`graphics.vsync`) there is no limit unless the game sets a cap, which is used
as it is. With vsync on the display is the limit.

A covered window is known on SDL3 on macOS, X11 and Wayland. Windows, and every
GLFW build, cannot say; it counts as unfocused there.

## Rejected
- Presenting a blank frame every frame when nothing is drawn, so vsync paces it:
  19 % of a core on an empty project, against 6 % without (owner, 2026-12-03).
- A fixed sleep per frame: it drifts, and bursts after a stall.
- A limiter at exactly the refresh: it and vsync disagree by a hair and drop frames.

## Why
With nothing presented nothing waited: an empty project ran at 27 000 fps on
1.3 cores (2026-12-03). DR-0011: no work without a reason.

## What would reverse it
The RHI's display clock, which waits before the frame starts.
