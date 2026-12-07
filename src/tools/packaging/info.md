---
status: as-built
tier: working
verified: 2026-12-07
covers:
  - src/tools/packaging/
tests:
  - tests/package_closure_test.cpp
  - tests/clip_cook_test.cpp
---
# Packaging closure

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

`platforms/<id>.platform.json`: what each platform requires of a package (layout, min OS,
signing, rules with sources). Read by nothing yet; `docs/architecture/build-pipeline.md` (WO-127).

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
- **Not everything in `engine_build` is covered.** Kit compilation, the player
  copy and `assets/` whitelisting are still inline and untested. They fail
  loudly (a missing `.so` or player binary is immediately obvious), which is why
  they were left; worth revisiting when the Windows port makes packaging
  cross-platform.
- **The ordering assertions are partly vacuous.** They detect an unsorted walk
  only on a filesystem that returns creation order; on one that returns sorted
  entries they pass either way. Stated here and in the test, because a test that
  cannot fail is worse than no test if you believe it can. Measured on APFS
  2026-08-02: deleting the sort in `meshClosure`/`shaderFiles` fails 1 assertion,
  but deleting it in `materialFiles` fails **none** — that fixture's filenames
  happen to come back ordered. So `materialFiles`' determinism rests on reading
  the code, not on the test. Fixing it needs a fixture whose creation order is
  deliberately the reverse of its sort order.
