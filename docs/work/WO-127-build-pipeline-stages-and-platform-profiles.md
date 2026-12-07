---
status: plan
id: WO-127
title: The build pipeline's stages, with every platform's rules in data
program: portability
priority: P2
size: L
state: done
depends: []
touches:
  - src/tools/engine_build.cpp
  - src/tools/packaging/
  - scripts/engine_doctor.py
done: 2026-12-07
evidence: platform_profile_test, binary_inspect_test, build_layout_test; shipped_player_check.py passes; Last Rotor and a demo project built to a verified .app + .dmg
source: owner 2026-12-07 (build for each platform, rules fluid); docs/architecture/build-pipeline.md
---
## Why
`engine_build` copies loose files into `dist/` for the machine it runs on. No minimum OS is set anywhere: each build gets the build machine's default, and nothing says so. Platforms change their rules every year, so the rules must live in data that one edit changes (`build-pipeline.md` §1).

## Done when
- [x] `engine_build` runs the stages of `build-pipeline.md` §2, each a `STAGE` record in the result file; pack, stage, sign and package are skipped when their inputs are unchanged (a rebuild of an unchanged project: 4.5 s)
- [x] profiles load from `src/tools/packaging/platforms/`; a schema error, an unknown step, or a rule with no `source`/`checked` is refused by name (`platform_profile_test`)
- [x] `project.json` `"build"`: app id, name, version, icon, and per platform min OS, archs and channel; a min OS below the floor is refused naming the rule
- [x] the min OS reaches the whole shipping tree's configure (Rust and the libgui cargo build included) and is read back from every binary (§3); a slice built for a newer OS fails the check (`binary_inspect_test`'s mutations)
- [x] preflight lists every missing tool and unmet channel rule at once, before anything is cooked
- [x] `engine_doctor check` warns on a mandated or recommended rule checked more than 180 days ago
- [x] `--platform <p>` (the flag `engine_build` already had) with the host's platform as default; `shipped_player_check` passes, reading the new records

## Contract
A project with no `"build"` block builds as today, at the profile's default min OS.

## Not in scope
Each platform's layout, signing and package (WO-129, WO-130 and later orders); the pack format (WO-128).
