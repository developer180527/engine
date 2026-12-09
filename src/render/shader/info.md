---
status: as-built
tier: working
verified: 2026-12-09
covers:
  - src/render/shader/
tests:
  - tests/shader_select_test.cpp
  - tests/render_pipeline_test.cpp
---
# Shader loading

## Purpose
Turn a cooked `.cshader` into a live bgfx program, so the shaders a game runs
are **content it ships** rather than byte arrays the engine was compiled with.

`ForwardPipeline` still embeds its programs (`pipeline/shader_blobs.h`, built
from `shaders/bgfx/*.slang`, WO-147), so the only shaders the pipeline's own
passes execute are the ones the engine binary was built with. That is the concrete mechanism behind finding R3 — `IRenderPipeline`
cannot be a real customization point while the shaders are baked into the
executable.

A `.cshader` names the renderer it was cooked for (WO-146). The index holds
only bgfx's, so a wgpu shader of the same name never shadows one, and
`selectVariant` refuses another renderer's by that name rather than reporting
a missing profile.

## Known limitations
- **Only the standard forward program is cooked.** Shadow, line and skinned
  programs are still compiled in.
- **No hot reload.** A re-cooked shader is not picked up without a restart, even
  though the cook pipeline already watches files.

## How a shader is found — no registry
A shipped dist has **no `registry.db`** (`engine_player` sets
`openAssetDatabase = false`) and resolves everything by paths baked into cooked
content. So the library indexes `<cache>/shaders/*.cooked` by the name each
`.cshader` carries *inside itself*. Identical in dev and dist, no manifest to
keep in sync, and cheap precisely because the closed-feature rule keeps shader
counts small.

The engine's own `standard.shader` reaches a project's `.cache` because
`CookService` scans the engine's shader directory as a **second asset root**
(`ENGINE_DEFAULT_ASSETS_DIR`, `$ENGINE_ASSETS` overrides). Engine defaults are
always in scope, even under `SceneClosure` — no scene references a `.shader`, so
a scoped cook would otherwise produce no programs at all.

## Ordering: one attach when the project is known
When the runtime boots with a project, it hands the renderer the cache root
*before* `Renderer::init()`, so the pipeline attaches once, against the cooked
program. `openProject()` then sets the same root again, which does nothing.
Before WO-063 the root arrived only with `openProject()`, after `init()`: the
pipeline built the compiled-in fallback and was re-attached straight away.

A project opened *later* (the editor hub) still needs the re-attach:
`setShaderCacheRoot()` with a new root re-attaches, mirroring
`setShadowResolution()`. Without it the whole path silently no-ops and every
shader edit appears to do nothing.
