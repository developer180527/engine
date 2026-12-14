---
status: as-built
tier: working
verified: 2026-12-14
covers:
  - src/assets/cookers/shader/
  - modules/assetlib/src/formats/shader_asset.cpp
tests:
  - tests/shader_cooker_test.cpp
  - tests/slang_shader_cook_test.cpp
parses-external-input: true
---
# Shader cooking

## Purpose
Turn shaders from compile-time `#include`d byte arrays into **cooked assets that
publish a declared interface**, so a material can stop being a fixed C++ struct.

Today [`material.h`](../../../render/material.h) hardcodes five fields
(`baseColorTexture`, `normalMapTexture`, `baseColorFactor`, `roughness`,
`metallic`). "Custom material" therefore means "recompile the engine". Once a
shader declares its own parameters, a material is a shader reference plus
values — and a project can define its own look without touching engine source.
That is Phase 5 of `docs/plans/renderer-audit-and-plan.md`, finding R3.

## The anti-bloat rule
> **Features are a closed list the shader author declares. A material selects a
> combination; it can never author one.**

Unreal's permutation explosion — and the DDC scale, stripping callbacks, PSO
precaching, and static-switch footguns built to survive it — all follow from
letting materials generate shader code. Refusing that one thing keeps the full
variant matrix (`2^features × profiles`) small enough to simply cook all of it,
with no stripping infrastructure at all. `kMaxShaderFeatures = 8` is enforced at
parse time so the rule can't erode quietly.

## Source invalidation
Slang stage sources and the modules they `import` (or `#include`) are real
inputs but not registry assets, so `addDependency(UUID)` cannot express them.
They are returned from **`declaredInputs()`** instead, and the PIPELINE hashes
each one into the cook key (`collectSourceTree()` walks them transitively). Without this, editing shading code looked like "my edit did nothing".

It scans rather than preprocesses, so an include under a false `#if` is still
declared — over-approximating re-cooks unnecessarily, which is the safe
direction.

This used to hash the tree inline into `settingsFingerprint`. Declaring the paths
instead is what makes the omission of an input TESTABLE: `cook_deps_test` perturbs
every declared input of every registered cooker and requires the key to move, so
a cooker added later with an undeclared second input fails a test instead of
silently serving stale output. Ordering no longer matters either — the key sorts
declared inputs, so cross-machine determinism does not rest on the include walk
being stable.

With no profile this host can emit, `settingsFingerprint` fails and the shader
fails by name, before a cook is spent on it (WO-117).

## Parameter packing
Parameters do not each get their own GPU uniform. They pack into a shared `vec4`
at a declared float offset — a hand-declared material constant buffer. bgfx
uniforms are set per-draw, so a dozen tiny uniforms is a dozen `setUniform`
calls per draw; and the existing shaders already pack this way (`u_params.y` is
roughness), so the format describes the shaders **as they are** rather than
requiring a shading rewrite in the same change.

## Slang, for every renderer (WO-146, WO-147, WO-090)
Every shader is Slang. A `.shader` names its `"renderer"` (`bgfx`/`wgpu`/`librhi`) and either `"slang"` (both
stages in one file, `vsMain`/`fsMain`) or `"vertex"` and `"fragment"` (entry `main`);
`"vertexEntry"`/`"fragmentEntry"` override. `slangc_invoke` runs slangc (pinned by DR-0013, fetched by
`cmake/EngineSlang.cmake`; `$ENGINE_SLANGC` at cook time) once per stage and feature combination, warnings as
errors; its version is in the key. A manifest value of the wrong type is that file's error, never the cook's.
The sources it names are joined to its directory in the platform's separators: on Windows a `\\?\` root
joined to `bgfx/vs.slang` named no file (WO-157).
**bgfx** (`metal`, `spirv`, `dxbc` on Windows only; cshader v5): SPIR-V by way of GLSL, the built-in programs'
flags; `bgfx_container` wraps it in bgfx's v14 container (uniforms from spirv-cross, MSL for Metal), and the
cook fails when the stages' varyings hashes differ. The `.cshader` names its renderer (`profilesFor`) and its
entry points; a file whose variants are another renderer's than the one it names does not load, and each
renderer refuses the other's by name (G3): `WgpuRenderer::useShader`, `rshader::selectVariant`. **Textures by
name (wgpu).** A wgpu `.shader` declares its textures as a name and a fallback (`{ "name": "baseColor",
"fallback": "white" }`); bgfx's `uniform` and `stage` are refused, because where a texture binds is the
shader's. Each compile also writes Slang's reflection (`slang_reflect`), and the cooked shader (version 3)
carries every global texture and sampler as a binding (name, group, binding, kind), used by a stage or not.
The cook fails when a declared texture is not a `Texture2D` the shader has (listing those it has), when a
feature would add, remove or move a binding (one layout serves every variant), or when a resource is outside
space 0. A declared texture's `stage` is its WGSL `@binding`.

**Vertex inputs (wgpu).** The cooked shader (version 4) records each vertex input as
the cooked mesh attribute it reads (`assetlib::VF_*`, by its semantic:
`POSITION`, `NORMAL`, `TANGENT`, `TEXCOORD0`/`TEXCOORD`, `TEXCOORD1`, `COLOR`,
`BLENDINDICES`, `BLENDWEIGHT`) and the WGSL `@location` it is at. The
semantic comes from Slang's reflection, the location from the WGSL itself:
slangc 2026.19 reflects other indices than it writes when a struct input sits
beside a loose one. An input of another semantic, two of one, or one a feature
adds, removes or moves fails the cook by name.

**Instance data (bgfx).** `i_data0` to `i_data3` take `TEXCOORD31` counting down, as this bgfx's
`BGFX_CONFIG_INSTANCE_DATA_FIRST_TEXCOORD` says. D3D matches inputs by semantic, so bgfx's old `TEXCOORD7`
refused every instanced pipeline on D3D12 while Metal and Vulkan, which map by name, drew (WO-157).

A bgfx `.shader` keeps the earlier form: parameters packed into uniforms by
offset, samplers with their `uniform` and `stage`. A wgpu `.shader` may not
declare `parameters` yet: and the wgpu renderer's per-draw data is a storage buffer
(G4) whose layout comes with its opaque pass.

**librhi (WO-090).** `metallib` cooks on a Mac only (Apple's Metal compiler, whose `--version` is in the key);
SPIR-V and DXIL come with librhi's other ports. One metallib per stage, librhi's `shaders/` and the engine's
on the include path (declared inputs), warning 39029 off as librhi's manual says. Refused by name: a global
not librhi's own (`rhi_*`) and any vertex input (bindless, no vertex buffers). No `parameters` yet; `samplers`
are a name and a fallback, at most 8, each a slot in order: the cook defines `MATERIAL_<name>=<slot>` and the
shader reads `materialTexture(MATERIAL_<name>)` (`shaders/librhi/ material.slang`), so an undeclared name
fails the cook naming it. Its `"vertexInputs"` (semantics) define `MESH_<semantic>`, which is what gives
`shaders/librhi/mesh.slang` that reader; the renderer refuses a mesh lacking one. Cooker v6.

## Known limitations
- **Consumed for the standard forward program only.** `ForwardPipeline` loads it
  through `ShaderLibrary` (verified in a shipped dist); the shadow, line and
  skinned programs are still compiled in.
- **`standard.shader` declares zero features.** Skinning is currently a separate
  vertex source (`shaders/bgfx/vs_skinned.slang`) rather than a define; folding
  it in is the natural first real use of the variant matrix.
- `compileSlang` runs slangc through `engine::os::runProcess` (posix_spawn, or
  CreateProcessW on Windows); a Windows host's cook, and its DXBC, have not yet
  been run end to end.
