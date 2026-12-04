---
status: plan
id: WO-117
title: The cooker says what went wrong — unreadable sources, unreadable settings, hostile cache names, its own log
program: assets
priority: P2
size: M
state: todo
depends: []
touches:
  - src/assets/cookers/cook_service.cpp
  - src/assets/cookers/mesh/mesh_cooker.cpp
  - src/assets/cookers/texture/texture_cooker.h
  - modules/assetlib/src/cook/result_file.cpp
  - modules/assetlib/src/ddc/manifest.cpp
  - tests/cook_hardening_test.cpp
source: external review, 2026-12-04 (4.2–4.7); open-questions.md, Cooking and assets
---
## Why
Six open questions about the cooker, which a review raised again. Each one means a failure either is not reported, or is reported somewhere nobody looks.

## Done when
- [ ] **An unreadable source file is an error by name,** not skipped as if it had never existed.
- [ ] **A cooker can say "I could not read my settings".** `settingsFingerprint` returns a result that can fail, so an empty string no longer means two things.
- [ ] **The cook worker's result file is fuzzed,** in the shape of `fuzz_ddc_manifest_test`, not only truncated (`cook_hardening_test`).
- [ ] **Cache manifests refuse Windows device names** (`CON`, `AUX`, `COM1`…, with or without an extension) and names over 255 characters, as `script_paths.h` already does for scripts. Reachable only from a hostile shared cache, so: refused, logged, the entry skipped.
- [ ] **`assetlib` logs through a hook** the engine sets, not `printf`, so its messages reach the engine's log and its level filter.
- [ ] **`estimatePeakBytes` is compared with what a cook really used** on the mesh corpus, and the gap is written down (it decides how many cooks run at once).
- [ ] Each fix has a test that fails first.

## Log
