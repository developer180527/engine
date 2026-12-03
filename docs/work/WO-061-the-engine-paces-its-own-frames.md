---
status: plan
id: WO-061
title: The engine paces its own frames, and draws none without a reason
program: providers
priority: P1
size: M
state: done
done: 2026-12-03
evidence: commits d6bd2f8, 2866e39, 0ad2617, 5223968; tests frame_pacer_test, editor_redraw_test, frame_pacing_window_test, editor_smoke; measurements in the Log (2026-12-03)
depends: []
touches:
  - src/runtime/runtime_frame.cpp
  - src/render/renderer/device.cpp
  - src/runtime/platform/platform.h
  - src/runtime/platform/glfw_platform.cpp
  - src/runtime/platform/sdl3_platform.cpp
  - src/editor/editor_app.h
  - src/tools/engine_player.cpp
  - tests/empty_game_budget_test.cpp
  - src/runtime/frame_pacer.h
  - src/runtime/frame_pacer.cpp
  - tests/frame_pacer_test.cpp
  - tests/frame_pacing_window_test.cpp
  - tests/eng_wait_events_window_test.cpp
  - src/editor/core/redraw.h
  - tests/editor_redraw_test.cpp
  - src/runtime/runtime.h
  - src/runtime/runtime_boot.cpp
  - src/capi/eng_capi.cpp
  - include/eng/eng_engine.h
  - src/project/project_context.h
  - src/render/renderer.h
  - src/render/renderer/extract.cpp
  - docs/process/decisions/DR-0040-vsync-paces-the-limiter-caps.md
source: review 2026-10-07 (empty project, build-prof, Metal), item 1; owner rule on idle cost (DR-0011); industry research 2026-10-07 (below)
---
## Why
With no camera, an empty project runs at about 19 000 frames a second on 1.6 CPU cores: the loop's only brake is waiting for vsync, and nothing waits for vsync when nothing is presented.

That happens in real games too: loading screens, scene transitions, a UI-only menu. And waiting for vsync does not always block even when something is presented: a covered macOS window, vsync switched off, or a driver that ignores it. The engine's rule is that it does no work without a reason (DR-0011), so it needs a limiter that holds whatever the GPU API does.

Measured 2026-10-07, before:

| | empty project | camera + light + cube |
|---|---|---|
| frame rate | ~19 000 fps | 120 fps (vsync) |
| CPU | 162 % | 11.6 % |

The editor also draws continuously: 3 164 frames in 26.4 s (120 fps) on the WO-033 check project with nobody touching it.

## What engines do (researched 2026-10-07, sources at the end)
- **The display sets the timing when it can; a sleep limiter is the cap and the fallback.** Unity ignores its software `targetFrameRate` on desktop when vsync is on, and calls software timing "subject to microstuttering". Godot keeps vsync on by default, and its `max_fps` cannot exceed the refresh rate with vsync on.
- **The limiter keeps a running target time, not a fixed sleep.** Godot's `OS::add_frame_delay` advances a target by one frame, sleeps only the remainder, then clamps the target to within one frame of now. That prevents a burst of catch-up frames after a stall and drift building up. Its own comment warns that a fixed sleep "is not recommended to use … as a FPS limiter".
- **A cap below the refresh rate must divide it.** Android's Swappy shows that 30 fps on a 60 Hz screen paced by sleeping gives 49/16/33 ms frames. Unity on mobile rounds a target down to a divisor of the refresh rate.
- **Unfocused is not the same as unseen.** Bevy's game preset runs at full rate when focused and drops to about 60 Hz unfocused. Godot's editor drops to about 10 fps unfocused, and Unreal's editor has "Use Less CPU when in Background". When the window cannot be seen, Godot sleeps instead of drawing, and Microsoft's DXGI sample stops rendering and blocks on window events.
- **Editors redraw on change.** Godot's editor redraws only when something changed. It has an "update continuously" switch for debugging and an update spinner that turns on every redraw, so a panel redrawing for nothing shows at once. Bevy's app preset redraws only on events or an explicit request.
- **Waiting for the display before a frame starts** is better still (DXGI waitable swap chain, `CAMetalDisplayLink`, Vulkan/Android present timing), but bgfx hides the swap chain. That belongs to the RHI: [`open-decisions.md`](../rhi/open-decisions.md) decision 8.

## Done when
- [x] **a decision record**: the display (vsync) sets the frame timing whenever it does; the engine's sleep limiter caps the rate below it and holds the rate when waiting for vsync does not block. It names the three window states below, and says the RHI's display clock (decision 8) replaces the sleep where it exists
- [x] ~~nothing drawn is still a frame~~ **changed by the owner, 2026-12-03:** when no view rendered the last picture is cleared and then nothing is presented; the limiter holds the rate
- [x] **who paces** (DR-0030): the limiter runs inside `engStep` only when the host asks the engine to pace (`ENG_PACING_ENGINE`, the default for `engine_player` and the editor). With `ENG_PACING_HOST` (a display link, `requestAnimationFrame`, an embedding app's loop) `engStep` never sleeps, and reports the next frame's deadline so the host can schedule it
- [x] **the limiter**: a running target time advanced by one frame period, a sleep on an OS timer for the remainder (never a spin, never a poll), and the target clamped to within one frame of now after each frame (Godot's rule). The period is the display's refresh, or the game's cap if lower
- [x] **caps divide the refresh**: with vsync on, a cap is rounded down to the refresh rate divided by a whole number (on 120 Hz: 120, 60, 40, 30…), and the rate actually used is reported. With vsync off any cap is allowed. The cap is a project setting and can be changed at run time, so a game can drop to 30 on battery
- [x] **three window states**:
  - *focused*: full rate (or the cap);
  - *unfocused*: a separate rate, set separately for games and for the editor (defaults written in the decision record, starting from the researched ones: games keep their rate, the editor drops to about 10 fps);
  - *unseen*, meaning minimised, or fully covered where the OS reports it (macOS `NSWindow.occlusionState`; on Windows and Linux, what the platform offers or written down as unavailable): nothing is rendered.
- [x] **unseen does not poll**: the wait blocks on window events until the next simulation step is due, and at most 0.1 s when the simulation is paused or stopped (it was no timeout until BUG-0121). Before, it was `waitEvents(0.1)`, ten wake-ups a second whatever the simulation needs. The simulation keeps its fixed rate unless the game pauses it
- [x] **the editor redraws only for a reason**: input, a change to the scene or a panel, a running simulation, a playing animation, an asset finishing loading, or an explicit request. An "update continuously" switch exists for debugging, and a redraw indicator (Godot's spinner) shows each redraw in development builds. An editor left alone draws about nothing, measured
- [x] **measured after**, same machine and build as before: the empty project at or under the refresh rate, with its CPU recorded here as the budget; camera + light + cube unchanged or better; the idle editor's frame rate, focused and unfocused
- [x] **a gate**: a windowed check (runs where there is a display; skipped, and says so, where there is not) opens an empty project for a few seconds and fails if frames exceed the refresh rate by more than 5 % or CPU exceeds the recorded budget. Removing the limiter turns it red, checked
- [x] **the same check with vsync off, and with a 30 fps cap**: the limiter alone holds the rate, and frame-time spread at the cap is recorded (the stutter Swappy describes is what this would show)

## Contract
Nothing: a game that sets no cap gets the display's refresh rate. A platform that cannot report the refresh rate uses 60 Hz and logs it once. A platform that cannot report occlusion treats a covered window as unfocused. The headless runtime has no frames to pace: its fixed tick is unchanged.

## Not in scope
- waiting for the display before the frame starts (RHI, decision 8)
- bgfx's memory and per-frame fixed cost (WO-062)
- keyboard polling (WO-064)
- the job pool's idle behaviour (WO-065)

## Sources (read 2026-10-07)
- Godot: [`Engine.max_fps`](https://docs.godotengine.org/en/stable/classes/class_engine.html), [`OS` low-processor mode](https://docs.godotengine.org/en/stable/classes/class_os.html), [`add_frame_delay`](https://github.com/godotengine/godot/blob/master/core/os/os.cpp), [`EditorSettings`](https://github.com/godotengine/godot/blob/master/doc/classes/EditorSettings.xml)
- Unity: [`targetFrameRate`](https://docs.unity3d.com/ScriptReference/Application-targetFrameRate.html), [`OnDemandRendering`](https://docs.unity3d.com/ScriptReference/Rendering.OnDemandRendering.html)
- Unreal: [`UEditorPerformanceSettings`](https://dev.epicgames.com/documentation/unreal-engine/API/Editor/UnrealEd/UEditorPerformanceSettings), [editor frame-rate caps](https://larstofus.com/2024/05/19/unreals-secret-editor-framerate-caps/)
- Bevy: [`UpdateMode`](https://docs.rs/bevy/latest/bevy/winit/enum.UpdateMode.html), [`WinitSettings`](https://github.com/bevyengine/bevy/blob/main/crates/bevy_winit/src/winit_config.rs)
- Platforms: [Android Frame Pacing](https://developer.android.com/games/sdk/frame-pacing), [DXGI 1.3 waitable swap chains](https://learn.microsoft.com/en-us/windows/uwp/gaming/reduce-latency-with-dxgi-1-3-swap-chains), [`CAMetalDisplayLink`](https://developer.apple.com/documentation/quartzcore/cametaldisplaylink), [`NSWindow.occlusionState`](https://developer.apple.com/documentation/appkit/nswindow/occlusionstate-swift.property)

## Log
- 2026-12-03 — **The limiter, the blank frame, caps and the engStep window states.** SDL3 build, no build type set, 120 Hz Mac, `engine_host`, empty project:

  | | frame rate | CPU |
  |---|---|---|
  | no camera, before | ~27 000 fps | 133 % |
  | no camera, blank frame and limiter | 118 fps (startup included) | 19 % |
  | no camera, limiter alone | 118 fps | 5.5 % |
  | no camera, blank frame alone | 115 fps | 19 % |
  | camera, 30 fps cap | 30.0 fps, p50 33.33 ms, p99 34.3 ms, none late | not recorded |

  - **Finding: the blank frame costs 14 points of CPU over the limiter alone.** Both hold the rate. Kept, because this order asks for it; worth a decision against the idle-cost rule.
  - **Not built yet:** the next frame's deadline for host pacing; the run-time cap through the C API; `frameBegin` hosts (the editor, `engine_host`) ticking while unseen; the editor's redraw-on-change and 10 fps unfocused rate; the windowed gate; vsync off. Unfocused and unseen have not been tested with a real window.
- 2026-12-03 — **The blank frame is off** (the owner's decision on the finding above): an empty project with no camera is 118 fps (startup included) at 6 % CPU, from 19 %. D3D12 presents even an undrawn frame, so a few frames are cleared, one for each buffer; that is from bgfx's source, not run on Windows.
  - **The gate, `frame_pacing_window_test`** (`gui`; not in CI, whose runners have no reliable display): an empty game 122.4 fps on 120 Hz (limit 126) at under 5 % of a core, and a 30 fps cap. On SDL3 also: the unfocused cap, and minimised: no drawing, one wake-up in 0.5 s with no simulation, 59 steps in 60 wake-ups a second with one. With the limiter removed it fails, checked.
  - **Not covered by it:** a covered window, vsync off (the engine has no such setting yet), and the editor.
- 2026-12-03 — **Review, checked with a real window (BUG-0114, BUG-0115).** `engWaitEvents` with infinity aborted a Debug GLFW build and was an undefined conversion on SDL3 (UBSan); NaN likewise. The rule is now one for both backends and in eng_engine.h: 0 no wait, negative or infinite until an event, NaN refused. A cap within 1 % below the refresh was ignored (143 on 144 Hz ran at 144); it is now rounded down like any other. Also measured: minimised, `engStep`'s wait does take OS events off SDL's queue, but none is lost (the restore reaches the host's next pump); the header's "never pumps events" now says that. `eng_wait_events_window_test` (gui) pins the waits on both backends.
- 2026-12-03 — **Second review (BUG-0120, BUG-0121).** A 60 fps cap on a 60.02 Hz display ran at 30: the tolerance is now 0.2 %. Minimised and not simulating, the wait had no timeout, so a job's main-thread callback never ran; it is now at most 0.1 s (10 wake-ups a second, 0.4 % of a core). The window test subtracts OS events from its wake-up counts: macOS sent 87 HDR events in one second and failed it.
- 2026-12-03 — **Owner: the 0.1 s wait while unseen and not simulating stays** (BUG-0121). Waking only for finished work belongs with the editor's redraw-on-change.
- 2026-12-03 — **Host pacing, run-time caps, the unfocused editor.**
  - `engSetFrameCap`, any time. `EngStepInfo` gains `frame_rate` (the rate in use) and `next_frame_seconds` (host pacing: when the next frame is due). `eng_wait_events_window_test`, both backends: a host sleeping `next_frame_seconds` with a 30 fps cap gets 30 frames in a second.
  - The editor is capped at 10 fps while not playing and no window of it, detached panels included, has the focus. Playing, the project's caps apply. Measured on SDL3: 10.0 fps. The focused editor was not measured: macOS did not focus it when launched from a script.
  - **Left:** redraw on change and its indicator, vsync off, a covered window in a test, `frameBegin` hosts drawing while unseen, the measurements table.
- 2026-12-03 — **The editor draws only for a reason; vsync off; covered windows; unseen `frameBegin` hosts.** 120 Hz Mac, SDL3 and GLFW, no build type.

  | | frames | CPU |
  |---|---|---|
  | idle editor, focused, before | 120 a second | not recorded |
  | idle editor, after | 1 a second | 1.4 % (GLFW), 1.3 % (SDL3) |
  | editor with a Spinner in the scene | 120 a second | not recorded |

  - `edui::Redraw` decides, `editor_redraw_test` (unit) and four new `--smoke` checks prove it on a real editor. The idle check failed at 361 frames in 3 s while a reason was present (a template's spinning cube).
  - `graphics.vsync: false` and `setVsync`. Vsync off: 122.4 fps with no cap (limit 126), 50.0 with a 50 cap, 30.0 drawing at a 30 cap, p50 33.3 ms, p99 35.2 to 35.5 ms. With the pacer not told about vsync, the 50 cap ran at 40 and the test failed, checked.
  - A covered window (SDL3, macOS): not drawn, 10 wake-ups a second with no simulation, 60 steps a second with one, drawn again when uncovered.
  - The editor, the project hub and `engine_host` skip drawing while unseen; `frameBegin` no longer stops on a zero-size window.
  - **Not run:** Windows and Linux windows; a window that reports zero size (macOS does not). GLFW cannot say a window is covered.
  - A small scene (`basic3d`, `engine_host`, Release, GLFW, 1500 frames): 2.2 s of CPU with the unseen checks in the frame loop and 2.2 s without, so they cost nothing measurable.
- 2026-12-03 — **Measured after, done.** RelWithDebInfo like October's, but SDL3 (the default since), `engine_host`, startup subtracted, 120 Hz Mac:

  | | before (October) | after |
  |---|---|---|
  | empty project | ~19 000 fps, 162 % | 122 fps, 2.9 to 3.5 % (one run read 131.8 fps; startup time varies and is subtracted) |
  | camera + light + cube | 120 fps, 11.6 % | 120 fps, 14.1 to 17.1 % |
  | idle editor | 120 fps | 1 fps, 1.1 to 1.2 % |

  - **The small scene's CPU is higher than October's, and pacing is not why:** with `paceFrame` taken out of the same build it is 15.4 to 16.7 %, against 14.1 to 16.6 % with it. October's run cannot be repeated exactly: its scene and build directory are gone, and the window library has changed. What did raise it is not known.
  - The gate's CPU budget for an empty project stays 25 % of a core; it measures 3.6 %.
  - **Editor, unfocused:** 10.0 fps when it has a reason to draw (measured earlier). Idle and unfocused was not measured on its own.
- 2026-12-03 — **Owner: the engine picks no rate of its own.** Vsync off with no cap used to be held near the refresh; it is now unlimited (39 471 fps on an empty window, measured). With vsync on the display is the limit, as before. The editor turns vsync off only while playing such a project.
