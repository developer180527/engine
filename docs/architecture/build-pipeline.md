---
status: as-built
verified: 2026-12-10
covers:
  - src/tools/engine_build.cpp
  - src/tools/packaging/
---
# The build pipeline: a project into each platform's own package

> **As-built 2026-12-07** (WO-127..131): macOS verified end to end; Linux,
> Windows and notarizing written but not yet run. iOS and Android follow their ports.

## 1. The rule: policy in data, mechanism in code, vendor churn in vendor tools

Platforms change their rules every year: Play's target API, Apple's SDK
floor, Windows' signing reputation. A pipeline that writes those rules into
code is rewritten every year. So there are three layers, and each change
lands in exactly one:

| Layer | Holds | Changes when |
|---|---|---|
| **Platform profile** (`src/tools/packaging/platforms/<id>.platform.json`) | what the platform requires: layout, min OS floor and default, signing kind, package formats, channels, and each rule with its source and the day it was checked | a platform changes a rule: edit one file |
| **Project build settings** (`project.json` `"build"`) | what this game wants: app id, name, version, icon, and per platform its min OS, archs and channel | the game's owner decides |
| **Steps** (`src/tools/engine_build.cpp`, `src/tools/packaging/build_layout`) | how: `apple-bundle`, `codesign`, `notarize`, `dmg`, `flat-folder`, `signtool`, `zip`, `tar.gz`; later `gradle-project`, `xcode-project` | a new kind of package exists |

A profile names steps; steps are shared (`apple-bundle` serves macOS and iOS,
`flat-folder` serves Windows and Linux). **Adding a platform is a profile and
any step it lacks, nothing else.** On mobile the final assembly is the
vendor's own toolchain (a generated Gradle project, a generated Xcode project),
because Google and Apple move their rules into those tools first. Desktop
formats are simple and stable, so desktop targets assemble them directly.

## 2. The stages

```
preflight → cook → compile → pack → stage → sign → package → verify
```

| Stage | Does | Fails by name when |
|---|---|---|
| preflight | resolves providers per target (WO-086), reads the profile and the project's settings, and checks every tool a step needs (Xcode, `notarytool`, `signtool`, docker for the sniper container) and every rule a channel requires; every problem is listed at once | a provider choice is impossible; a tool is missing; the project's min OS is below the profile's floor; a channel's rule is unmet |
| cook | every asset, as today | as today |
| compile | the shipping tree (`build-ship/<platform>-<minOs>-<archs>`) in Release, at the target's min OS and archs, with no editor, tools or tests; then each kit (a kit names its engine-tree `"target"`) against it. Symbol splitting is not done yet: Release carries no debug info to split | |
| pack | cooked content into packs: one shared, one per level (WO-128); every cooked template in the shared one (WO-110) | |
| stage | the profile's layout | |
| sign | the profile's signing step, the identity read from a secret | no identity where the channel requires one; else signs ad-hoc or not at all, as a warning |
| package | the profile's formats | |
| verify | the profile's checks on the finished package: `packs-intact`, `codesign-strict`, `minos-matches`, `max-glibc`, `rpath-origin`, `authenticode`, and the game run for 120 frames from `/` and from another folder (`runs-from-root-cwd`, `runs-from-other-cwd`) with the package unchanged afterwards (`bundle-unchanged-after-run`). `--no-run`, or no display for a game with a renderer, skips the run and says so | any check fails |

Each stage is a `STAGE` record in the result file (with `DIST`, `APP`,
`PLAYER`, `CONTENT`, `PACKAGE`), read alike by the editor, CI and a farm.
Output: `<dist>/<platform>/`. Unchanged packs, stage, sign and package are
skipped (`.cache/build/<platform>/state.json`). Publishing is the owner's act.
`--list-targets` prints the platforms as JSON for the editor's Build window,
which runs `engine_build` as a child process (WO-131).

## 3. Minimum OS: one setting, three places, checked

The project picks a min OS per platform at or above the profile's floor (the
profile's default when it picks none). The profile's `minOs.appliesTo` says
where it goes, and verify checks each:

- **compile**: the whole shipping tree, third-party included
  (`CMAKE_OSX_DEPLOYMENT_TARGET`, `_WIN32_WINNT`, `ANDROID_PLATFORM`): one
  library built for a newer OS raises the real floor unnoticed.
- **metadata**: `LSMinimumSystemVersion`, `MinimumOSVersion`, the Windows
  manifest's `supportedOS`, Gradle's `minSdk`.
- **verify**: read back from every binary: Mach-O `LC_BUILD_VERSION`, the PE
  subsystem version, Linux's highest `GLIBC_` symbol (its floor is the build
  container's glibc).

A store's floor (Play's target API, Apple's SDK floor) is about how the game
is built, not where it runs: a profile `rule` with a `value` preflight checks.

## 4. Keeping the rules true

A rule is `mandated` (enforced), `recommended` (guidance) or `chosen` (ours);
the first two name a `source` and a `checked` date, and `engine_doctor check`
warns when that is over 180 days old. A changed rule changes a profile and its
test, never a step.

## 5. Signing secrets

Identities are never in the project. A profile names a secret
(`secret:macos.identity`); `engine_build` reads `ENGINE_SECRET_<PLATFORM>_<NAME>`
from the environment: `..._MACOS_IDENTITY` (codesign identity),
`..._MACOS_NOTARY_PROFILE` (a `notarytool` keychain profile; notarizing also
needs a `Developer ID Application` identity), `..._WINDOWS_SIGNING` (the
certificate's SHA-1 thumbprint), `..._WINDOWS_TIMESTAMP_URL` (optional).
Without an identity a build signs ad-hoc (macOS) or not at all, and says that
Gatekeeper and Smart App Control will block it elsewhere; a channel that needs
notarizing refuses at preflight.

## 6. What the runtime does for any of it to work

Content is found beside the executable and read through one mount; a game
writes only in its user folder (`src/core/content/info.md`, WO-128).

## 7. Platforms

| Platform | Status | Package | Notes |
|---|---|---|---|
| macOS | built, verified (WO-129) | `.app` in a `.dmg` or `.zip`; notarized when the secrets are set | kits signed in `Contents/Frameworks` |
| Linux | written, not run (WO-130) | `.tar.gz`; `$ORIGIN/lib` rpath; the `steam` channel builds in the sniper container | the container digest is not pinned yet, so preflight refuses `steam`; AppImage and Flathub are later channels |
| Windows | written, not run | folder in a `.zip`, Authenticode | MSIX / MSIXVC for the Store later |
| iOS | after the port | `.ipa` via xcodebuild | game code static (WO-025); privacy manifest |
| Android | after the port | `.aab` + universal `.apk` via Gradle | packs map onto Play Asset Delivery |
