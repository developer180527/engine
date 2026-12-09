---
status: as-built
tier: working
verified: 2026-12-09
covers:
  - src/assets/cookers/material/
  - modules/assetlib/src/formats/material_asset.cpp
tests:
  - tests/material_cooker_test.cpp
parses-external-input: true
---
# Material cooking

## Purpose
Make a material **a shader reference plus values**, instead of a fixed C++
struct. This is the payoff of the declared interface built in
`src/assets/cookers/shader/`, and the second half of Phase 5 /
finding R3 in `docs/plans/renderer-audit-and-plan.md`.

[`material.h`](../../../render/material.h) hardcodes five fields, so the set of
things a material can express is compiled into the engine. A `.material` names
a `.shader` and supplies values for the parameters **that shader declared** — so
a project defines its own look without touching engine source.

The `shader` path is looked for beside the material, at the project root, under
`assets/`, and last among the engine's own shaders (CookService's engine assets
root), so `"shader": "standard.shader"` works with no copy in the project and a
project's copy wins. A failed lookup lists every place tried.

## Names are resolved at COOK time
The cooker reads the shader's declared interface, checks every parameter and
sampler name, validates arity, fills defaults, and emits finished float blocks.
The runtime therefore does **no name lookup and no validation** — it uploads
bytes. A misspelled parameter is a failed cook, not a silent no-op at 60 Hz:

```
Cook FAILED: assets/materials/rust.material — material does not match shader "standard":
  parameter "roughtness" is not declared by the shader (declared: baseColorFactor, roughness, metallic)
  texture "emissive" is not a sampler declared by the shader (declared: baseColor, normalMap)
```

## Blocks are complete, never sparse
Uniform blocks are built from the **shader's** parameter list, not from what the
material happened to set, and unset parameters carry the shader's declared
defaults. A sparse block would leave whatever the previous draw wrote in the
gaps — the classic "looks right alone, wrong next to another object" bug, which
is miserable to diagnose because each material is individually fine. Same rule
for samplers: every declared sampler emits a binding, so an unset stage gets its
fallback rather than the last texture bound there.

## A texture is named; where it binds is the renderer's (WO-146)
Each cooked texture carries the shader's name for it (`.cmat` version 4;
`MaterialTexture::name`, `Material::TextureBind::name` at runtime), and a
texture with no name does not load. bgfx binds by the `uniform` and `stage`
beside it, as before; the wgpu renderer finds the name among its cooked
shader's bindings (`WgpuRenderer::useMaterial`). On a Slang shader `uniform`
is empty: the material says which texture, never where.

## Known limitations
- **~~Mesh-EMBEDDED materials still use the fixed struct.~~ Done (Phase 5
  step 4).** A cooked mesh's `CookedMaterial` records become the standard
  shader's declared form when the mesh loads (`AssetService`, the async
  loader's upload), so every material the renderer sees is block-shaped, and
  the fixed upload path is deleted. An authored `.material` differs only in
  naming its own shader.
- **Texture paths are not resolved to UUIDs.** `CookContext` exposes
  `addDependency(UUID)` but no registry lookup, so the cooked material carries
  the authored path and the runtime resolves it through `AssetService`. This
  also means a material does not currently declare a dependency edge on its
  textures. (The `.shader` manifest IS declared — through
  `declaredInputs()`, which takes paths rather than UUIDs. Textures could be
  declared the same way; they are not yet, because a material's cooked bytes do
  not depend on a texture's CONTENT, only on the path it names.)
  In a DIST there is no registry to resolve those paths, so packaging does it:
  `pkg::resolveMaterialTextures` (`src/tools/packaging/`) looks each texture up
  in the dev machine's registry and writes the material into the package with
  its `cooked` fields filled with cache-relative paths (`84aa16e`: before it,
  every textured material in a shipped game bound its white fallback).
- **A `.material` that does not parse fails before its cook** (WO-117); it
  used to key as the string "unparsed".
- **No material instancing.** Every `.material` is standalone. Unreal's
  Material/Material-Instance split exists to avoid recompiling shaders per
  material — here materials never trigger compilation at all, so the split buys
  nothing yet. Revisit if shared-parameter-block editing becomes a real workflow.
- **`.mat` is still mapped to `AssetType::Material`** for legacy scans but has
  no cooker; `.material` is the cookable unit.
