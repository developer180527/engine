---
status: plan
id: WO-127
title: The build pipeline's stages, with every platform's rules in data
program: portability
priority: P2
size: L
state: todo
depends: []
touches:
  - src/tools/engine_build.cpp
  - src/tools/packaging/
  - scripts/engine_doctor.py
source: owner 2026-12-07 (build for each platform, rules fluid); docs/architecture/build-pipeline.md
---
## Why
`engine_build` copies loose files into `dist/` for the machine it runs on. No minimum OS is set anywhere: each build gets the build machine's default, and nothing says so. Platforms change their rules every year, so the rules must live in data that one edit changes (`build-pipeline.md` §1).

## Done when
- [ ] `engine_build` runs the stages of `build-pipeline.md` §2, each recording to the result file; a stage whose inputs are unchanged is skipped
- [ ] profiles load from `src/tools/packaging/platforms/`; a schema error, an unknown step, or a rule with no `source`/`checked` is refused by name (`platform_profile_test`)
- [ ] `project.json` `"build"`: app id, name, version, icon, and per platform min OS, archs and channel; a min OS below the floor is refused naming the rule
- [ ] the min OS reaches the whole shipping tree's configure and is read back from the binary (§3); a mutation (one library built for a newer OS) fails verify
- [ ] preflight lists every missing tool and unmet channel rule at once, before anything is cooked
- [ ] `engine_doctor check` warns on a mandated or recommended rule checked more than 180 days ago
- [ ] `--target <platform>` with the host's platform as default; the existing `shipped_player_check` passes unchanged

## Contract
A project with no `"build"` block builds as today, at the profile's default min OS.

## Not in scope
Each platform's layout, signing and package (WO-129, WO-130 and later orders); the pack format (WO-128).
