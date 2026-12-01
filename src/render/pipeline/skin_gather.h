#pragma once
// ── skin_gather — one draw's bones, from the skeleton's palette (WO-053) ─────
//
// A skinned range's vertices index its BONE MAP (Mesh::boneMap), not the
// skeleton. Its draw uploads palette[map[0]], palette[map[1]], ... in map
// order, so a vertex's joint i reads the map's i-th bone. A range without a
// map draws with the palette as it is, as before maps existed.
//
// Pure: no GPU, no ECS. The opaque and shadow passes call it per range;
// skin_gather_test pins it.
#include <cstdint>
#include <cstring>

#include "core/bone_limit.h"   // kMaxDrawBones

namespace skin {

// The most matrices one draw uploads: the skinning shaders' u_boneMatrices
// (core/bone_limit.h) and assetlib::kBoneMapMax.
inline constexpr uint32_t kDrawBones = (uint32_t)kMaxDrawBones;

struct Upload {
    const float* matrices = nullptr;   // column-major mat4s, back to back
    uint32_t     count = 0;            // matrices
};

// `palette` holds `paletteBones` mat4s. `scratch` holds kDrawBones mat4s and
// receives the gathered ones when there is a map. A map entry past the
// palette (a stale mesh against a newer skeleton) uploads the identity, and a
// map longer than kDrawBones is cut there: never a read outside either array.
inline Upload gatherBones(const float* palette, uint32_t paletteBones, const uint16_t* map, uint32_t mapCount,
                          float* scratch) {
    if (!palette || !paletteBones) return {};
    if (!map || !mapCount) return {palette, paletteBones < kDrawBones ? paletteBones : kDrawBones};
    if (mapCount > kDrawBones) mapCount = kDrawBones;
    static constexpr float kIdentity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    for (uint32_t i = 0; i < mapCount; ++i) {
        const float* m = map[i] < paletteBones ? palette + (size_t)map[i] * 16 : kIdentity;
        std::memcpy(scratch + (size_t)i * 16, m, 16 * sizeof(float));
    }
    return {scratch, mapCount};
}

}  // namespace skin
