#pragma once
// ── bone_limit — how many bones a skeleton, and one draw, may have ───────────
//
// Two limits, and until WO-053 they were one number (128) for three reasons
// at once: the vertex's 8-bit joint index into the WHOLE skeleton, the
// per-entity mat4[128] palette, and the shaders' u_boneMatrices.
//
// kMaxSkeletonBones (1 024) — the most bones a skinned mesh's skeleton may
//   have: ozz's ceiling (ozz::animation::Skeleton::kMaxJoints). The cook back
//   end REFUSES a rig over it by name; the animator does not animate one that
//   arrives some other way (a kit, the SDK), with a warning. Palettes hold the
//   whole skeleton, sized from classes (animation/skin_palette.h).
//
// kMaxDrawBones (128) — the most bones ONE DRAW uploads: the skinning
//   shaders' uniform array (shaders/bgfx/skin.slang's kBoneRows, which
//   vs_skinned.slang and vs_shadow_skinned.slang size u_boneMatrices by:
//   kMaxDrawBones * 4 float4s), which render_pipeline_test
//   checks against this constant. A cooked submesh lists the skeleton bones
//   it uses in a BONE MAP of at most this many (assetlib::kBoneMapMax), its
//   vertices' 8-bit joints index the map, and the cook splits a submesh that
//   weights more (assets/cookers/mesh/bone_maps.cpp).
//
// The limit used to be stated six times, and the copies disagreed: the back
// end allowed 256, so a 200-bone rig cooked and then never animated (WO-040).
// Everything takes these from here.
//
// No dependencies: SkinnedMesh is a simulation-facing component.
inline constexpr int kMaxSkeletonBones = 1024;
inline constexpr int kMaxDrawBones     = 128;
static_assert(kMaxDrawBones <= 256, "a cooked vertex stores joint indices (into its bone map) as uint8");
static_assert(kMaxDrawBones <= kMaxSkeletonBones, "one draw's bones are some of the skeleton's");
