---
status: plan
id: WO-117
title: The cooker says what went wrong — unreadable sources, unreadable settings, hostile cache names, its own log
program: assets
priority: P2
size: M
state: done
done: 2026-12-04
evidence: tests/cook_hardening_test.cpp (unreadable sources and settings); tests/texture_format_test.cpp (the target fails and keys meshes); tests/fuzz_cook_result_test.cpp (corpus tests/fuzz/corpus/cook_result/, in both sanitizer jobs); tests/cook_infra_test.cpp (device names); tests/assetlib_log_test.cpp; docs/architecture/asset-cook-architecture.md section 8 (the estimate, measured); BUG-0190..0194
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
- [x] **An unreadable source file is an error by name,** not skipped as if it had never existed.
- [x] **A cooker can say "I could not read my settings".** `settingsFingerprint` returns a result that can fail, so an empty string no longer means two things.
- [x] **The cook worker's result file is fuzzed,** in the shape of `fuzz_ddc_manifest_test`, not only truncated (`cook_hardening_test`).
- [x] **Cache manifests refuse Windows device names** (`CON`, `AUX`, `COM1`…, with or without an extension) and names over 255 characters, as `script_paths.h` already does for scripts. Reachable only from a hostile shared cache, so: refused, logged, the entry skipped.
- [x] **`assetlib` logs through a hook** the engine sets, not `printf`, so its messages reach the engine's log and its level filter.
- [x] **`estimatePeakBytes` is compared with what a cook really used** on the mesh corpus, and the gap is written down (it decides how many cooks run at once).
- [x] Each fix has a test that fails first.

## Log
- 2026-12-04: done. Each fix failed first.
  - **Unreadable sources** (BUG-0193): keyless, so "up to date", never cooked or said. Now Failed by name, said once, cooked again once readable; an unreadable folder's assets keep their records.
  - **Unreadable settings**: `settingsFingerprint` returns `SettingsFingerprint`, which can fail; the asset fails by name on both cook paths. Texture and mesh fail on an unknown `COOK_TEX_TARGET` (it cooked bc, BUG-0194), material on a manifest that does not parse, shader with no profile. The mesh key ignored the target (BUG-0190); every mesh re-cooks once.
  - **Result file**: parse and writer side by side in `cook_result_file.h`; `fuzz_cook_result_test` requires anything accepted to be what the writer writes. The old parse failed at once (BUG-0191, 12 seeds); after, 200,000 cases clean, 20,000 under ASan/UBSan. Full unit lane plain and ASan/UBSan, and TSan on the cook tests: clean.
  - **Manifest names** (BUG-0192): device names and names Windows shortens refused; the check is shared with `script_paths.h` in `assetlib/file_names.h`. A refused name is a miss, as before.
  - **Log hook**: 59 prints through `assetlib::log`; `engine::routeAssetLibLog` sends them to elog.
  - **Estimate**: 144 of 150 mesh cooks at or under it; 3 with 4K textures in separate files 5 to 12× over. Written in the cook architecture doc, section 8; the fix (count a mesh's images) is not done here.
