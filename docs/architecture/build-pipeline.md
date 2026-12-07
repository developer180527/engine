---
status: plan
covers:
  - src/tools/engine_build.cpp
  - src/tools/packaging/
---
# The build pipeline: a project into each platform's own package

> **Status: plan, 2026-12-07.** `engine_build` today cooks, builds a shipping
> player and copies loose files into `dist/` for the machine it runs on. This
> is what it becomes: a fixed set of stages, with every platform's rules in
> data. WO-127..130 build it; Windows, iOS and Android follow their ports.

## 1. The rule: policy in data, mechanism in code, vendor churn in vendor tools

Platforms change their rules every year: Play's target API, Apple's SDK
floor, Windows' signing reputation. A pipeline that writes those rules into
code is rewritten every year. So there are three layers, and each change
lands in exactly one:

| Layer | Holds | Changes when |
|---|---|---|
| **Platform profile** (`src/tools/packaging/platforms/<id>.platform.json`) | what the platform requires: layout, min OS floor and default, signing kind, package formats, channels, and each rule with its source and the day it was checked | a platform changes a rule: edit one file |
| **Project build settings** (`project.json` `"build"`) | what this game wants: app id, name, version, icon, and per platform its min OS, archs and channel | the game's owner decides |
| **Steps** (`src/tools/packaging/steps/`) | how: `apple-bundle`, `codesign`, `notarize`, `dmg`, `flat-folder`, `signtool`, `tar.gz`, `gradle-project`, `xcode-project` | a new kind of package exists |

A profile names steps; steps are shared (`apple-bundle` serves macOS and iOS,
`flat-folder` serves Windows and Linux). **Adding a platform is a profile and
any step it lacks, nothing else.** On mobile the final assembly is the
vendor's own toolchain (a generated Gradle project, a generated Xcode project),
because Google and Apple move their rules into those tools first. Desktop
formats are simple and stable, so desktop targets assemble them directly.

## 2. The stages

```
preflight → resolve → cook → compile → pack → stage → sign → package → verify
```

| Stage | Does | Fails by name when |
|---|---|---|
| preflight | reads the profile and the project's settings; checks every tool a step needs (Xcode, `notarytool`, `signtool`, the build container, Gradle) and every mandated rule a channel requires | a tool is missing or too old; the project's min OS is below the profile's floor; a channel's rule is unmet (an iOS upload built below the SDK floor) |
| resolve | providers per target (WO-086, as today) | a choice is impossible |
| cook | every asset, as today | as today |
| compile | the shipping tree in Release with LTO and dead stripping, at the target's min OS and archs; symbols split off (dSYM, PDB, `.debug`) and kept beside the package, never in it | |
| pack | cooked content into packs: one shared, one per level (WO-128) | |
| stage | the profile's layout | |
| sign | the profile's signing step, the identity read from a secret | no identity where the channel requires one; else signs ad-hoc or not at all, as a warning |
| package | the profile's formats | |
| verify | the profile's checks on the finished package | any check fails |

Every stage records to the framed result file `engine_build` already writes,
so the editor, CI and a farm read the same records. Each stage's output is
keyed by the hash of its inputs, so a rebuild redoes only what changed.
Publishing (store upload) is not a stage: it is the owner's act.

## 3. Minimum OS: one setting, three places, checked

The project picks a min OS per platform at or above the profile's floor (the
profile's default when it picks none). The profile's `minOs.appliesTo` says
where it goes, and verify checks each:

- **compile**: the whole shipping tree, engine and third-party included, is
  configured with it (`CMAKE_OSX_DEPLOYMENT_TARGET`, `_WIN32_WINNT`,
  `ANDROID_PLATFORM`); one library built for a newer OS raises the real floor
  without anyone deciding it.
- **metadata**: what the OS reads before it runs the game
  (`LSMinimumSystemVersion`, `MinimumOSVersion`, the Windows manifest's
  `supportedOS`, Gradle's `minSdk`).
- **verify**: read back from the binary: Mach-O `LC_BUILD_VERSION`, the PE
  subsystem version, Linux's highest `GLIBC_` symbol version. Linux has no
  version setting; its floor is the build container's glibc.

A store's floor is a different thing: Play's target API and Apple's SDK floor
are rules about how the game is built, not where it runs, and live in the
profile's `rules` with `value`s that preflight checks.

## 4. Keeping the rules true

A rule is `mandated` (the platform enforces it), `recommended` (its guidance)
or `chosen` (ours). A mandated or recommended rule names its `source` and its
`checked` date. `engine_doctor check` warns when one is older than 180 days:
someone reads the source again and either bumps the date or changes the rule.
A changed rule changes a profile and the test that holds it, never a step.

## 5. Signing secrets

Identities are never in the project. A profile names a secret
(`secret:macos.identity`); `engine_build` reads it from the environment or the
OS keychain (`notarytool`'s keychain profile, Azure Artifact Signing's
environment). Without one, a build signs ad-hoc (macOS) or not at all, and
says what that costs: Gatekeeper and Smart App Control block such a game on
other machines.

## 6. What the runtime must do for any of it to work

- **Find content beside the executable, not in the working folder.** A game
  opened from Finder starts in `/`. Every read goes through one mount layer:
  loose `.cache/` in development, packs in a shipped game (WO-128).
- **Write only in the user folder** (the profile's `userDir`): signed bundles
  are read-only, and Program Files is not writable.

## 7. Platforms

| Platform | Status | Package | Notes |
|---|---|---|---|
| macOS | WO-129 | `.app` in a `.dmg` or `.zip`, notarized | kits signed in `Contents/Frameworks` |
| Linux | WO-130 | `.tar.gz` built in the sniper container | AppImage and Flathub are later channels |
| Windows | after the port | folder in a `.zip`, Authenticode | MSIX / MSIXVC for the Store later |
| iOS | after the port | `.ipa` via xcodebuild | game code static (WO-025); privacy manifest |
| Android | after the port | `.aab` + universal `.apk` via Gradle | packs map onto Play Asset Delivery |
