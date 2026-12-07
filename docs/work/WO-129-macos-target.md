---
status: plan
id: WO-129
title: macOS target — a signed, notarized .app in a .dmg
program: portability
priority: P2
size: M
state: todo
depends: [WO-127, WO-128]
touches:
  - src/tools/packaging/
  - src/tools/packaging/platforms/macos.platform.json
source: owner 2026-12-07; macos.platform.json's rules
---
## Why
A game built on a Mac should reach another Mac as a double-clickable app that Gatekeeper opens. Today it is a folder and a `run.sh`.

## Done when
- [x] `apple-bundle`: `Contents/MacOS`, `Frameworks` (kits), `Resources` (packs, icon), `Info.plist` from the project's settings and the min OS
- [x] `codesign`: inside out, Hardened Runtime, secure timestamp; ad-hoc with a warning when no identity is set
- [x] `notarize`: `notarytool` with a keychain profile, then `stapler`; skipped with a warning without one, refused for the `direct` and `steam` channels (the refusal is proven; the `notarytool` run is not, for want of a Developer ID on this Mac)
- [x] `dmg` and `zip`
- [x] verify: `codesign --verify --strict`, min OS read back, the app run from `/` for 120 frames (windowed; headless when the renderer is none), the bundle unchanged after
- [ ] the Last Rotor builds to a `.app` that opens by double-click on this Mac
