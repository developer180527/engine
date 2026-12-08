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
  - include/eng/eng_components.h
source: owner 2026-12-08 (a realistic water plugin); src/assets/cookers/shader/info.md (materials as a shader plus values)
---
## Why
A material is three numbers (`EngMaterialDesc`: base colour, roughness, metallic) on the engine's one shader. Water, foliage, skin, glass or a stylised look cannot be made without changing the engine. The shader cooker already publishes a shader's declared interface; what is missing is a material that names a project's own shader and sets its parameters.

## Done when
- [ ] a shader under a project's or plugin's `content/` (Slang, DR-0013) declares its parameters, textures and features; it cooks per renderer through the shader cooker and DDC (WO-090's path), and a shader a renderer cannot cook is refused at cook time by name
- [ ] a material asset names that shader and sets values; `engCreateMaterial` takes a shader and parameters by name; Lua sets them
- [ ] a transparent or refracting shader declares that it reads the scene's colour or depth, and is drawn after opaque objects (with WO-133 when it lands; before it, refused by name)
- [ ] **No permutation explosion, no compile stutter** (Unity's variant counts, Unreal's PSO stutter and its retrofitted precaching; research 2026-12-08): a shader over its declared permutation cap is refused at cook by name; every pipeline a game can use (material × pass × vertex format) is known at cook and made at load; a test counts pipelines made after the first frame: zero
- [ ] the editor's material inspector is built from the declared parameters
- [ ] **Proof:** a sample water shader (scrolling normals, depth-faded colour, Fresnel) on a plane, on bgfx and on librhi, as reference images

## Not in scope
Shader graphs. Permutations beyond the declared feature list (the shader cooker's anti-bloat rule).
