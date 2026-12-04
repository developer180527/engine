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
- 2026-12-04: the corpus, the digest and the comparison are in; three causes found on one Mac and fixed, each shown first. Open: what the legs report.
  - **Digest**: `scripts/cook_digest.py cook` cooks 11 sources (CesiumMan, Duck with a normal map, a JPEG, bunny, walk.fbx, an embedded-texture FBX, 2CylinderEngine, a scene) with engine_cook into a fresh cache; 13 files hashed, primaries by source path. Shaders left out (per-platform by design, cook doc section 9). Every full-matrix leg runs it; `cook-compare` fails on any difference, naming the file and the legs, and feeds the nightly alarm.
  - **Uuid sibling names** (BUG-0195): a mesh's textures were `<uuid>_tN.ctex`, stored in the mesh. Now named by the texture's bytes; mesh cooker v25. `real_gltf_test` cooks CesiumMan as two assets and compares; it failed before.
  - **FMA** (BUG-0196, DR-0043): every cooked file changed with `-ffp-contract=off`, so arm64 and x86-64 were cooking different bytes. Off for every target; `fp_contract_test` fails at -O0 and -O2 without it.
  - **sincos** (BUG-0197): a no-build-type `build` still cooked walk.fbx differently. Optimized, Clang merges sin and cos into Apple's `__sincosf_stret` (differs in the last bit); assimp was -O0 there only. assimp is now optimized in every configuration. No flag stops the merge (`std::sin(float)` is `__builtin_sinf`).
- 2026-12-04: CORE-MATH embedded, by decision (DR-0044), before the legs reported. Apple's libm against the correctly rounded answer: `sinf` off on 1.4% of inputs in [-10, 10], `atanf` 6%, `powf(x, 1/2.4)` 0.7%, `sin` 4%.
  - 40 functions (19 × float/double + sincos) at commit 8cbfce9f, unmodified; `cr_libm.c` names them as the C library and the compilers do; linked whole (`-force_load`, `--whole-archive`, `/WHOLEARCHIVE`). Windows: clang-cl, required; `__imp_` pointers because the UCRT is a DLL. Compiled here for both Windows targets: no compiler-rt helpers needed.
  - `cr_libm_test` (BUG-0199): 39 failures with the system's functions, none with the shim. engine_cook imports no maths function but fmod, ldexp, frexp (exact).
  - walk.fbx cooks new bytes; no build type, Debug and Release agree on all 13 files. Not covered: DR-0044.
- 2026-12-04: the first full run with CORE-MATH (56a8548): the three Linux legs (x64 GCC, x64 Clang, arm64 GCC) cook all 13 files to the same bytes; macOS differs from them on one, the primary of `box_embedded.fbx` (its texture agrees). The Windows legs did not link (BUG-0201: the UCRT's `hypotf` is inline in its header). Next: diff that primary.
