---
status: plan
id: WO-139
title: A project's or plugin's own shader in a material — Slang source with declared parameters, cooked per renderer
program: renderer
priority: P2
size: L
state: todo
depends: [WO-090]
touches:
  - src/assets/cookers/shader/
  - src/assets/cookers/material/
  - src/render/forward_pipeline.h
  - src/render/pipeline/
  - include/eng/eng_components.h
source: owner 2026-12-08 (a realistic water plugin); src/assets/cookers/shader/info.md (materials as a shader plus values); review 2026-12-08 (per-material programs already drawn in the opaque pass)
---
## Why
Half of this exists. A cooked material already names its own shader and sets values against that shader's declared interface (`src/assets/cookers/shader/info.md`), and the opaque pass already draws each material with its own cooked program, cached per (shader, feature mask) (`programFor`, `forward_pipeline.h`; `opaque_pass.cpp`). Checked 2026-12-08, what stops a water or foliage shader today:
1. **The run-time API cannot name a shader.** `EngMaterialDesc` is base colour, roughness and metallic; `engCreateMaterial` and Lua cannot pick a shader or set its parameters.
2. **Only the colour pass uses it.** The shadow pass binds no material: its programs are fixed (`shadow_pass.cpp`), so a shader that moves vertices (waves, wind) casts the shadow of the undeformed mesh, and an alpha-tested leaf casts a solid one.
3. **No home for a project's or plugin's shaders.** A `.shader` is found beside the material, at the project root, under `assets/` or in the engine's shaders; a plugin's `content/` (WO-136) is not on that list.
4. **Features are declared but unused.** `standard.shader` declares none, so the 8-slot feature mask has never selected a variant.
5. **The language is bgfx's `.sc`**, not Slang (DR-0013), and a shader is cooked for bgfx only.
6. **Nothing reads the scene behind it**, so water cannot fade with depth or refract.

## Done when
- [ ] **run time:** `engCreateMaterial` takes a shader by name and parameters by name (values, textures, features); Lua sets them; an unknown name is refused by name, not ignored
- [ ] **every pass:** a shader declares whether it moves vertices or discards pixels; if so, its own depth-only variant is cooked and the shadow and depth passes use it; otherwise they keep the shared program (no cost for the common case); a test: a displaced plane's shadow matches its displaced shape
- [ ] **search path:** a project's and each plugin's `content/` are on the shader search path, plugin shaders named `<plugin>/<shader>` so two plugins cannot collide
- [ ] **features used:** `standard.shader` declares its real options (normal map, alpha test, emissive) and a material's mask picks the variant, proving the path before a project relies on it
- [ ] **Slang source** with declared parameters, textures and features, cooked per renderer through the shader cooker and DDC (WO-090's path); a shader a renderer cannot cook is refused at cook time by name; `.sc` shaders stay until each is ported, and then leave (no second path kept)
- [ ] a transparent or refracting shader declares that it reads the scene's colour or depth, and is drawn after opaque objects (with WO-133 when it lands; before it, refused by name)
- [ ] **No permutation explosion, no compile stutter** (Unity's variant counts, Unreal's PSO stutter and its retrofitted precaching; research 2026-12-08): a shader over its declared permutation cap is refused at cook by name; every pipeline a game can use (material × pass × vertex format: the fixed set, WO-138) is known at cook and made at load; a test counts pipelines made after the first frame: zero
- [ ] the editor's material inspector is built from the declared parameters
- [ ] **Proof:** a sample water shader (moving vertices, scrolling normals, depth-faded colour, Fresnel) on a plane, made at run time through `engCreateMaterial`, on bgfx and on librhi, as reference images, with its shadow correct

## Not in scope
Shader graphs. Permutations beyond the declared feature list (the shader cooker's anti-bloat rule).
