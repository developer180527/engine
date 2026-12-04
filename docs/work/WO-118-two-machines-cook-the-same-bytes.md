---
status: plan
id: WO-118
title: Two machines cook the same bytes — macOS and Linux cook one corpus and compare, every night
program: assets
priority: P2
size: M
state: active
depends: []
touches:
  - .github/workflows/ci.yml
  - scripts/cook_digest.py
  - CMakeLists.txt
  - src/assets/cookers/mesh/cook_common.cpp
  - tests/real_gltf_test.cpp
  - tests/fp_contract_test.cpp
source: external review, 2026-12-04 (4.1); open-questions.md, Cooking and assets
---
## Why
A shared cook cache (the DDC) is safe only if two machines cook the same source into the same bytes. Nobody has checked that. `cook_determinism_test` checks one machine against itself. The decimator once cooked different LOD levels on x86-64 and arm64 from one mesh (`floor(NaN)`, recorded in `ci.yml`), and that difference was found by accident.

## Done when
- [x] The nightly macOS and Linux legs cook one fixed corpus (meshes, textures, a scene, clips) and upload a digest of every cooked file.
- [x] A step compares the digests and fails on any difference, naming the file and both machines.
- [ ] Every difference found is fixed or written down as a reason the cache keys by platform.

## Log
- 2026-12-04: `scripts/cook_digest.py cook` cooks 11 sources (13 files) with engine_cook on every full-matrix leg; `cook-compare` fails on any difference. Found on one Mac first and fixed: uuid sibling names (BUG-0195, mesh cooker v25), FMA fusing (BUG-0196, DR-0043), assimp at -O0 merging sin+cos (BUG-0197).
- 2026-12-04: CORE-MATH replaces the platform libm in every program (DR-0044, BUG-0199; `cr_libm_test`): Apple's `sinf` was off on 1.4% of inputs in [-10, 10], `atanf` 6%. engine_cook imports no maths function but fmod, ldexp, frexp.
- 2026-12-04: the first full run with CORE-MATH (56a8548): the three Linux legs agree on all 13 files; macOS differed on one byte of `box_embedded.fbx`, its material's roughness (Linux `0x3f5bcbcf`, macOS `0x3f5bcbd0`). Assimp's `1.0f - (sqrt(ShininessExponent) / 10.0f)`: libstdc++ has no global `sqrt(float)`, so it ran in double (BUG-0203; reproduced here with g++-16). The diff also showed the header's uuid, written by an in-process cook only (BUG-0202). Windows did not link (BUG-0201). Open: the next full run, Windows included.
