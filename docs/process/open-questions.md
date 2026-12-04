---
status: reference
---
# Known and not fixed

What is wrong, or is a cost we chose, and has no test. One bullet each. When one
is fixed, delete it; if it was a defect, add its line to [bugs/FIXED.md](bugs/FIXED.md).
An open defect with a record of its own: [BUG-0013](bugs/BUG-0013-the-source-import-upload-path-drops-cooked-roughness.md).
A `- **where** <path>` line under a bullet links it to the work orders that touch
that path: `work_orders.py brief` shows it to whoever starts one.

## CI

- **A bug on Linux or Windows can sit on main for a day.** Those four legs run
  nightly; only macOS runs on every push.
- **Pushes wait for the TSan lane (about 7 minutes).** Kept on purpose: the
  sanitizer lanes find the most bugs.
- **Building the tests is mostly linking.** About 85 test programs each link the
  whole engine, and the compiler cache does not cache links.

## Platforms

- **Windows kits built the C++ way do not link.** A DLL must resolve its symbols
  at link time, and `hot_reload_game` resolves them from the host at load. C kits
  (`ENG_CLIENT`) do not have this problem.
- **GLFW allocates outside the engine's heaps.** SDL3, the default, does not
  (WO-102). GLFW's half goes away with it (WO-103).
  - **where** src/runtime/platform/
- **Windows device names are accepted in cook-cache manifests** (`CON`, `AUX`,
  `COM1`, and names over 255 characters). Reachable only from a hostile shared cache.

## Cooking and assets

- **Nobody has checked that two machines cook the same bytes.** A shared cook
  cache depends on it. First step: cook one corpus on macOS and Linux and compare.
- **A cooker cannot say "I could not read my settings".** `settingsFingerprint`
  returns a string, so an empty one looks like "no settings".
- **An unreadable source file is skipped in silence.** It looks like it was never made.
- **The cook worker's result file is not fuzzed.** `cook_hardening_test` covers truncation only.
- **`estimatePeakBytes` is never compared with what a cook really used.**
- **`assetlib` prints with printf.** It cannot reach the engine's log, so it needs a hook.

## Rendering

- **A release build truncates material ids past 16 bits and mesh ids past 21.**
  Two materials could then share a batch and draw with the wrong one. Debug
  builds assert. The refusal belongs where the id is made.
- **One far object wastes sorting precision** (`depthOf`, `maxDist`). Harmless
  until transparency is sorted by depth.
- **A draw's uniforms have a hard limit.** bgfx on Metal has a fixed 8 MB buffer
  and no bounds check; `kMaxDrawsPerFrame` guards it. A new per-draw uniform lowers it.
- **No test looks at pixels.** Draws are counted, never seen.

## Runtime

- **Loading a kit takes about 1 second, most of it in the OS's loader** (measured
  2026-08-05). In the editor it is paid at Play.
- **`devMu` is contended between HID reports and hotplug.** Needs a lock-free device list.
- **World matrices are not cached.** Each request walks the parents, up to 256 deep.
- **Only one of the ten vendored libraries has a test that its memory lands on
  the engine's heap** (Recast/Detour, `nav_test`). A version bump could undo the rest.
  - **where** src/core/memory/info.md

## Physics and movement

- **Scaling an entity does not scale its collider.** Shapes come from
  `RigidBody`'s half-extents, not `Transform.scale`.
- **Bodies cannot be attached to things.** Bodies in hierarchies are refused, and
  constraints do not exist yet.
- **Who may move an entity is worked out at run time.** A designer learns that a
  write was dropped only when the debug watcher fires.
- **That rule is shaped like Jolt.** It reads `RigidBody::bodyType` and
  `CharacterController`; another mover needs a more general one.
