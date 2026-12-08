---
status: plan
id: WO-132
title: iOS and Android — the engine runs on phones on today's renderer, and CI plays a game on both
program: portability
priority: P2
size: L
state: todo
depends: [WO-025, WO-059]
touches:
  - src/runtime/platform/
  - src/core/os/
  - src/tools/packaging/platforms/
  - samples/last_rotor/
source: owner 2026-12-08
---
## Why
The engine runs on no phone. The renderer is not the reason: bgfx already draws with Metal on iOS and Vulkan or OpenGL ES on Android. What is missing is everything around it: a window and surface from UIKit or an Android activity, the app lifecycle, touch, files inside a bundle or an APK, and code that cannot be loaded at run time on iOS. A new renderer first would delay this, not enable it.

## Done when
- [ ] **Platform:** `sdl3_platform` (or a native one where SDL3 falls short, with the reason) creates the surface on iOS and Android
- [ ] **Lifecycle:** going to the background stops drawing and audio and keeps the world; coming back recreates the surface (Android destroys it) and carries on; a test fakes both on each OS
- [ ] **Files:** packs read from the app bundle (iOS) and the APK's assets (Android) through `core/os`, with no path written for one OS outside it
- [ ] **Input:** touch and an on-screen stick reach the action map like any device; a gamepad works on both
- [ ] **Code:** kits and the game link statically on iOS (WO-025 unparked); Lua runs unchanged
- [ ] **Packages:** `engine_build` makes an `.ipa` and an `.aab`, as `build-pipeline.md` lists
- [ ] **Memory:** the Last Rotor's footprint on a real iPhone and a real Android phone, by category, in this log, against the 240 MB the Mac shows
- [ ] **Kept honest:** CI boots the iOS simulator and an Android emulator and plays the Last Rotor's scripted run (WO-124) on each; one real phone of each runs it before this closes, since emulators show neither real GPU memory nor speed

## Not in scope
A new renderer (wgpu is WO-146, librhi WO-090). Store submission. Phone-specific art or controls beyond what playing needs.
