#pragma once
// ── bone_maps — which skeleton bones each submesh uses (WO-053) ──────────────
//
// A skinned vertex names its bones with four 8-bit joint indices, and one draw
// uploads at most assetlib::kBoneMapMax (128) bone matrices. Neither has to be
// the skeleton's size. So each submesh gets a BONE MAP: the sorted list of the
// skeleton bones its vertices weight, at most 128, and its vertices' joint
// indices are rewritten to index the map. The renderer gathers
// palette[map[i]] into the draw's uniform.
//
// A vertex used by two submeshes whose maps differ is DUPLICATED, so each
// copy's joints index its own submesh's map. Identical maps share one run of
// the table.
//
// A joint whose weight is exactly 0 is not "used": it is rewritten to 0 and
// never enters a map.
//
// MAPS ARE WRITTEN ONLY WHERE THEY ARE CHEAPER. A draw uploads its map's
// bones, so a mesh's sections cost the sum of their maps per item per pass
// (a section with the same map as the one before it costs nothing), where a
// mesh without maps uploads its whole palette once. On a skeleton of at most
// 128 bones the whole palette always fits one draw, so maps are written only
// when they send fewer matrices; otherwise the joints index the skeleton
// directly and every boneMapCount is 0, as before maps existed. A 65-bone
// humanoid with four overlapping sections sent 63% more bone bytes with maps
// than without (skinned_bench); a sword using 12 of the same 65 sends 82%
// fewer. Over 128 bones there is no choice: maps, split where needed.
//
// A submesh that weights more than 128 bones is SPLIT first: its triangles,
// in index order, are grouped greedily so each group needs at most 128, and
// each group becomes a submesh of the same material (the vertices on a group
// boundary are duplicated as above). The skeleton itself may have up to
// kMaxSkeletonBones (core/bone_limit.h).
#include <assetlib/mesh_asset.h>

#include "core/bone_limit.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace meshcook {

// The cooked skinned vertex, byte for byte the runtime's SkinnedVertex
// (render/skinned_vertex.h). 68 bytes.
struct CookedSkinnedVertex {
    float   px, py, pz, nx, ny, nz, tx, ty, tz, tw, u, v;
    uint8_t joints[4];
    float   weights[4];
};
static_assert(sizeof(CookedSkinnedVertex) == 68, "must match the runtime SkinnedVertex");

// The skinned stream as the back end builds it. `joints` is parallel to the
// vertices and holds SKELETON bone indices; the vertices' own `joints` bytes
// are written by assignBoneMaps.
struct SkinStream {
    std::vector<uint8_t>&                     vertexBytes;   // CookedSkinnedVertex[]
    std::vector<std::array<uint16_t, 4>>&     joints;        // skeleton bones, per vertex
    std::vector<uint32_t>&                    indices;
    std::vector<assetlib::MeshSubmesh>&       submeshes;
};

// What assignBoneMaps did, for the cook's notes.
struct BoneMapReport {
    bool     mapped        = false;   // false: joints index the skeleton, no maps
    uint32_t sectionsAdded = 0;       // submeshes the splits added
    uint32_t mappedBones   = 0;       // matrices per item per pass with maps
};

// Chooses maps or none (above), and with maps: splits the submeshes that need
// it, fills every submesh's boneMapOffset/boneMapCount, appends the maps to
// `table`, rewrites each vertex's joint bytes into its submesh's map and
// duplicates the vertices that need it (vertexBytes, joints, indices and
// submeshes grow). Without: writes each vertex's joint bytes as its skeleton
// bones. Returns "" or why the mesh cannot be cooked, by name.
std::string assignBoneMaps(SkinStream s, uint32_t boneCount, std::vector<uint16_t>& table,
                           BoneMapReport* report = nullptr);

}  // namespace meshcook
