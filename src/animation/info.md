---
status: as-built
tier: hardened
verified: 2026-12-07
parses-external-input: true
covers:
  - src/animation/
tests:
  - tests/fuzz_cooked_skin_test.cpp
  - tests/anim_pose_test.cpp
  - tests/clip_binding_test.cpp
---
# Animation

## This module knows no source format (WO-015)
Nothing in `src/animation/` includes Assimp or any parser (audit IMP-01, no
debt). Clips and skeletons reach it as engine types:
- `ozz_bridge.h`'s `finishOzzClip(raw, skel, name, mapped, total)` is the one
  place a clip is built: rest-pose keys for joints the clip leaves alone,
  validation, and the ozz build.
- `imp::buildOzzClip(const imp::Clip&, const Skeleton&)` and
  `imp::toAnimSkeleton(const imp::Skeleton&)` (`assets/anim_from_scene.h`)
  convert the import format and call it. The mesh cook back end and the
  standalone-clip reader both use them, so every clip is built identically.
- The Assimp-typed helpers (`extractSkeleton`, `extractBoneWeights`) live in
  the Assimp front end (`assets/import/frontend_assimp_skeleton.h`).

Rotations, bind and keys, are the source's right-handed Hamilton quaternions,
unconjugated; `rotationMatrix` (core/transform.h) is their row-vector matrix.
They were conjugated while the renderer drew rotations inverted (BUG-0255).
Pinned by `mesh_backend_test`, `anim_pose_test` and `rotation_convention_test`.

## Purpose
Skeletal animation: skeleton extraction from FBX (via Assimp), clip sampling,
pose blending, and bone-palette computation for GPU linear-blend skinning.

`skin_palette.h` owns the palettes themselves — 8 KB each, out of the ECS
component and into a slot pool with chunked, never-reallocated storage, because a
pointer handed to the renderer must stay valid while the GPU upload reads it.
`at()` is deliberately LOCK-FREE (an atomic chunk-pointer table): extraction calls
it once per skinned item from inside `jobs::parallelFor`, and the mutex it used to
take serialized every worker thread on the one path the pool exists to speed up.

## The Palette Layout Contract (GPU handoff)
Bone palettes upload as a RAW `vec4[512]` uniform array — bgfx does NOT prep
raw arrays the way it preps `u_model`, so they arrive in bx memory order
untouched: each bone's four float4s are its matrix's COLUMNS, and the skinned
shaders blend those columns and apply them as surface.slang's `apply` does
(`shaders/bgfx/skin.slang`; the `.sc` shaders wrote the same product as the
row-vector `mul(v, skin)`). Treating them as rows renders
exploded meshes even with a bit-perfect palette (diagnosed empirically with
identity/transposed-palette runs + screenshots). If the palette pipeline is
ever changed, keep `anim_pose_test`'s CPU-skin check AND an on-screen look —
CPU-correct does not imply GPU-correct here.

## The Precision Invariant (still applies)
SQT decomposition is slightly lossy for matrices with shear (baked pivot
chains), so the no-clip bind pose renders through the raw-matrix path
(`computeBindPoseWorldMatrices`, guaranteeing `IBM * world_bind ≈ identity`)
rather than any SQT round-trip.

## Crossfade (AnimatorSystem)
Changing `Animator.clip` while a clip is already bound auto-starts a crossfade
over `Animator.fade` seconds (0 = hard cut). The outgoing clip keeps advancing
during the fade; both are sampled per frame and mixed with ozz `BlendingJob`
(rest pose as the fallback layer) before the single `LocalToModelJob`. Each
entity holds two `SamplingJob::Context`s behind `unique_ptr` (the context type
is not movable) that swap roles on a clip switch — the incoming clip pays one
cold-cache frame, which is fine. `engineAnimPlay` is the C-API front door:
resolve path → `ClipLibrary` bind (cached) → set `Animator.clip`, and the
switch detection does the rest.

## Invariants
- Max 1 024 bones per skeleton, at most 128 per draw (512 vec4 uniforms), 4
  influences/vertex, weights sum to 1.
- Bone indices stored as normalized uint8 in the vertex, indexing its
  submesh's bone map (not the skeleton); decoded in the shader with
  `ivec4(a_indices * 255.0 + 0.5)`.
- Matrices are row-major, bx/bgfx row-vector convention: `child * parent`.
- Animation ticks even when gameplay is paused (editor scrubbing).
