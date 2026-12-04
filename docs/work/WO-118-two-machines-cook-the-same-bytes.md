---
status: plan
id: WO-118
title: Two machines cook the same bytes — macOS and Linux cook one corpus and compare, every night
program: assets
priority: P2
size: M
state: todo
depends: []
touches:
  - .github/workflows/ci.yml
  - tests/cook_determinism_test.cpp
source: external review, 2026-12-04 (4.1); open-questions.md, Cooking and assets
---
## Why
A shared cook cache (the DDC) is safe only if two machines cook the same source into the same bytes. Nobody has checked that. `cook_determinism_test` checks one machine against itself. The decimator once cooked different LOD levels on x86-64 and arm64 from one mesh (`floor(NaN)`, recorded in `ci.yml`), and that difference was found by accident.

## Done when
- [ ] The nightly macOS and Linux legs cook one fixed corpus (meshes, textures, a scene, clips) and upload a digest of every cooked file.
- [ ] A step compares the digests and fails on any difference, naming the file and both machines.
- [ ] Every difference found is fixed or written down as a reason the cache keys by platform.

## Log
