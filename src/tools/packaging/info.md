---
status: as-built
tier: working
verified: 2026-12-10
covers:
  - src/tools/packaging/
tests:
  - tests/package_closure_test.cpp
  - tests/clip_cook_test.cpp
  - tests/platform_profile_test.cpp
  - tests/build_layout_test.cpp
  - tests/binary_inspect_test.cpp
  - tests/pack_test.cpp
---
# Packaging: what a package holds, and how each platform lays it out

## Purpose
Answer what a shipped `dist/` must contain, as functions that can be tested
without running a build:

| Function | Question |
|---|---|
| `sceneMeshRefs` | Which objects ship at all? (each entity's mesh and the LOD levels a scene names, read from the cooked scene through `assets/cooked_scene.h`, WO-091) |
| `meshClosure` | What does each mesh need in order to look right? |
| `shaderFiles` | Will the shading the project authored actually run? |
| `materialFiles` | Will the looks the project authored be available? |
| `resolveMaterialTextures` | Will those materials find their textures in a dist with no registry? |
| `packagedClips` | Will every standalone animation clip be found by a runtime with no registry? |

The last two read the dev machine's asset registry, because a dist has none.
Both turn a SOURCE path (what a `.material` or a cooked scene names) into a
cooked file the runtime can find without a registry. `resolveMaterialTextures`
rewrites each material's `cooked` fields (`84aa16e`: before it, every textured
material in a shipped game bound its white fallback). `packagedClips` names each
cooked clip `.cache/anim/<assetlib::packagedClipFileName(source path)>`, the
name `ClipLibrary` looks up from the path a scene stores (WO-016: before it, a
dist carried only the clips someone had played in the editor).

## The pipeline's testable pieces (WO-127..130; `build-pipeline.md`)

| File | Does | Test |
|---|---|---|
| `platforms/<id>.platform.json`, `platform_profile` | each platform's layout, min OS floor and default, signing, packages, channels, verify steps, and rules with source and `checked` date; the project's `"build"` block resolved against it | `platform_profile_test` (an unknown step, a rule with no source, a min OS below the floor: each refused by name) |
| `build_layout` | an `.app`'s `Info.plist`, where each file goes in the layout, `checkMachO` (min OS and archs of every slice), `checkGlibc` (highest `GLIBC_` symbol), `Digest` (XXH64 keys for skipping unchanged stages) | `build_layout_test` (the plist passes `plutil -lint`) |
| `binary_inspect` | reads Mach-O (thin and fat), ELF and PE headers: each slice's min OS and arch, the highest `GLIBC_` symbol, `DT_RUNPATH`/`DT_RPATH`, the PE subsystem version; refuses truncated or hostile bytes | `binary_inspect_test` (synthetic binaries and 15000 mutations) |
| `pack_writer` | writes packs (`docs/contracts/pack-format.md`) and plans them: one per level, one shared | `pack_test` |

## The rule
> **Ship what the cooked asset REFERENCES, never what its filename suggests.**

A reference cannot drift from what the runtime resolves, because it is the same
string. A filename heuristic is a second, silent source of truth.

For shaders and materials the equivalent rule is **check names, not counts**: the
runtime resolves by the name declared *inside* each `.cshader`/`.cmat` (a dist has
no registry to map paths to uuids), so a package can hold plenty of files and
still provide nothing the game asks for. Both ship wholesale rather than by
closure — nothing in a scene references a material yet, and a `.cmat` is a few
hundred bytes — so the diagnostics below are the only thing standing between a
shadowed name and a silently wrong look.

## Determinism
Directory walks are sorted. `directory_iterator` order is filesystem-defined, and
a package that differs run to run makes "did this build change?" unanswerable —
the difference would only ever surface as a mysterious diff in shipped bytes.

## Known limitations
- **`packagedClips` is tested end to end, not here.** `clip_cook_test` cooks a
  clip through the real pipeline, packages it with `packagedClips` and loads it
  in a registry-free `ClipLibrary`; `package_closure_test` has no case of its
  own for it.
- **Not everything in `engine_build` is covered by unit tests.** Compile, sign,
  package and the verify run are exercised end to end by
  `scripts/shipped_player_check.py` and by building a project, not by a ctest
  case. The Linux (rpath, docker sniper) and Windows (signtool, Authenticode)
  paths have not been run on their own hosts yet.
- **The ordering assertions are partly vacuous**: they catch an unsorted walk
  only where the filesystem returns creation order. On APFS (2026-08-02),
  deleting the sort in `materialFiles` fails no assertion, so its determinism
  rests on reading the code until a fixture is created in reverse sort order.
