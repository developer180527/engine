## BUG-0115 — a frame cap within 1 % below the refresh was ignored
- found:     2026-12-03
- status:    fixed
- class:     logic
- where:     src/runtime/frame_pacer.h
- symptom:   `graphics.maxFps` 143 on a 144 Hz display ran at 144 fps; 119 on 120 Hz at 120; 59.5 on 60 Hz at 60. FramePacer's own contract (and DR-0040) is that a cap below the refresh is rounded DOWN to the refresh divided by a whole number, and is never exceeded.
- cause:     the divisor was `ceil(refresh / cap - 0.01)`. The 0.01 was meant for a display that reports a hair above its nominal rate (60.001 Hz with a cap of 60), but it is 1 % of the ratio, so every cap within 1 % below the refresh rounded to divisor 1.
- fix:       the tolerance is 1e-4: 60.001 Hz with cap 60, and 59.941 Hz with cap 59.94, keep the full rate; 143 on 144 Hz is 72.
- pinned-by: tests/frame_pacer_test.cpp
- lane:      unit
- proof:     the new cases fail before the fix ("144.000 Hz, cap 143.00: 144.000 fps", and the 119 and 59.5 cases); after, frame_pacer_test passes, the 60.001 Hz and 59.941 Hz cases included.

**Not decided here.** A cap just under the refresh is how players stay inside a
variable-refresh range; with vsync on, DR-0040 gives them refresh / 2 instead.
That is the decision as written, and VRR is not handled anywhere yet.
