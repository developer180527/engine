---
status: plan
id: WO-118
title: Two machines cook the same bytes — macOS and Linux cook one corpus and compare, every night
program: assets
priority: P2
size: M
state: done
done: 2026-12-04
evidence: CI run 47373316857 (d9353b4), cook-compare: 13 cooked files byte for byte the same on 6 machines (Linux x64 GCC/Clang, Linux arm64 GCC, macOS arm64, Windows x64/arm64 MSVC); scripts/cook_digest.py; tests/real_gltf_test.cpp; tests/frontend_assimp_test.cpp (2d); BUG-0195..0203; DR-0043, DR-0044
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
- [x] Every difference found is fixed or written down as a reason the cache keys by platform.

## Log
- 2026-12-04: `scripts/cook_digest.py` cooks 11 sources (13 files) on every full-matrix leg and `cook-compare` fails on any difference. Every cause found was fixed, none keyed by platform (asset-cook-architecture.md section 9: BUG-0195..0203, DR-0043, DR-0044). Run 47373316857 (d9353b4): all 13 files the same on all six legs, Windows included.
