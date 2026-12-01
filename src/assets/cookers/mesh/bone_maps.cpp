// ── bone_maps — see bone_maps.h ──────────────────────────────────────────────
#include "assets/cookers/mesh/bone_maps.h"

#include <algorithm>
#include <cstring>
#include <unordered_map>

namespace meshcook {

static_assert(assetlib::kBoneMapMax == (uint32_t)kMaxDrawBones, "a bone map is one draw's bones (core/bone_limit.h)");

std::string assignBoneMaps(SkinStream s, uint32_t boneCount, std::vector<uint16_t>& table, uint32_t* sectionsAdded) {
    using V = CookedSkinnedVertex;
    const size_t originalVertices = s.vertexBytes.size() / sizeof(V);
    if (s.joints.size() != originalVertices) return "internal: joints and vertices disagree";
    if (sectionsAdded) *sectionsAdded = 0;

    auto weightOf = [&](size_t v, int k) {
        float w;
        std::memcpy(&w, s.vertexBytes.data() + v * sizeof(V) + offsetof(V, weights) + k * sizeof(float), sizeof w);
        return w;
    };

    // 0. Split every submesh that weights more bones than one draw holds.
    //    Triangles are taken in index order and grouped greedily: a group
    //    takes the next triangle unless that would bring its bones past
    //    kBoneMapMax, and then the next group starts there. Each group is a
    //    contiguous run of the submesh's indices, so nothing is reordered; the
    //    groups keep the submesh's material, and a vertex two groups share is
    //    copied below like any vertex two submeshes with different maps share.
    //    A triangle weights at most 12 bones, so every group takes at least one.
    {
        std::vector<assetlib::MeshSubmesh> split;
        split.reserve(s.submeshes.size());
        std::vector<uint8_t>  inGroup(boneCount, 0);
        std::vector<uint16_t> groupBones;
        auto clearGroup = [&] {
            for (uint16_t b : groupBones) inGroup[b] = 0;
            groupBones.clear();
        };
        for (const assetlib::MeshSubmesh& sm : s.submeshes) {
            assetlib::MeshSubmesh cur = sm;
            cur.indexCount = 0;
            clearGroup();
            const uint32_t end = sm.indexOffset + sm.indexCount;
            uint32_t i = sm.indexOffset;
            for (; i + 3 <= end; i += 3) {
                uint16_t tri[12];
                int n = 0;
                for (uint32_t c = 0; c < 3; ++c) {
                    const uint32_t v = s.indices[i + c];
                    for (int k = 0; k < 4; ++k) {
                        if (weightOf(v, k) == 0.0f) continue;
                        const uint16_t b = s.joints[v][k];
                        if (b >= boneCount)
                            return "a vertex weights bone " + std::to_string(b) + " of a " + std::to_string(boneCount) +
                                   "-bone skeleton";
                        if (!inGroup[b] && std::find(tri, tri + n, b) == tri + n) tri[n++] = b;
                    }
                }
                if (cur.indexCount > 0 && groupBones.size() + (size_t)n > assetlib::kBoneMapMax) {
                    split.push_back(cur);
                    cur.indexOffset = i;
                    cur.indexCount = 0;
                    clearGroup();
                    n = 0;   // every bone of the triangle is new to the new group
                    for (uint32_t c = 0; c < 3; ++c)
                        for (int k = 0; k < 4; ++k) {
                            const uint32_t v = s.indices[i + c];
                            if (weightOf(v, k) == 0.0f) continue;
                            const uint16_t b = s.joints[v][k];
                            if (std::find(tri, tri + n, b) == tri + n) tri[n++] = b;
                        }
                }
                for (int t = 0; t < n; ++t) { inGroup[tri[t]] = 1; groupBones.push_back(tri[t]); }
                cur.indexCount += 3;
            }
            cur.indexCount += end - i;   // a stray tail of fewer than 3 indices stays with the last group
            split.push_back(cur);
        }
        clearGroup();
        if (sectionsAdded) *sectionsAdded = (uint32_t)(split.size() - s.submeshes.size());
        s.submeshes = std::move(split);
    }

    // The submesh whose map each vertex's joint bytes were written for, or -1.
    std::vector<int32_t> owner(originalVertices, -1);
    std::vector<std::vector<uint16_t>> maps(s.submeshes.size());

    for (size_t si = 0; si < s.submeshes.size(); ++si) {
        assetlib::MeshSubmesh& sm = s.submeshes[si];
        // 1. The bones this submesh's vertices weight.
        std::vector<uint16_t>& map = maps[si];
        for (uint32_t i = sm.indexOffset; i < sm.indexOffset + sm.indexCount; ++i) {
            const uint32_t v = s.indices[i];
            for (int k = 0; k < 4; ++k) {
                if (weightOf(v, k) == 0.0f) continue;
                const uint16_t b = s.joints[v][k];
                if (b >= boneCount)
                    return "a vertex weights bone " + std::to_string(b) + " of a " + std::to_string(boneCount) +
                           "-bone skeleton";
                map.push_back(b);
            }
        }
        std::sort(map.begin(), map.end());
        map.erase(std::unique(map.begin(), map.end()), map.end());
        if (map.empty()) map.push_back(0);   // nothing weighted: one entry, so the map is never "none"
        if (map.size() > assetlib::kBoneMapMax)   // step 0 made this impossible
            return "internal: a split submesh still weights " + std::to_string(map.size()) + " bones";

        // 2. Its place in the table: an identical earlier map is shared.
        size_t at = table.size();
        for (size_t sj = 0; sj < si; ++sj)
            if (maps[sj] == map) { at = s.submeshes[sj].boneMapOffset; break; }
        if (at == table.size()) table.insert(table.end(), map.begin(), map.end());
        if (table.size() > 0xFFFFu)
            return "the bone maps total " + std::to_string(table.size()) +
                   " entries; a mesh holds at most 65 535 (16-bit offsets)";
        sm.boneMapOffset = (uint16_t)at;
        sm.boneMapCount = (uint16_t)map.size();

        // 3. Rewrite the vertices into it, copying any written for another map.
        std::unordered_map<uint32_t, uint32_t> copyOf;
        for (uint32_t i = sm.indexOffset; i < sm.indexOffset + sm.indexCount; ++i) {
            uint32_t v = s.indices[i];
            if (v < originalVertices && owner[v] >= 0 && owner[v] != (int32_t)si && maps[(size_t)owner[v]] != map) {
                auto it = copyOf.find(v);
                if (it == copyOf.end()) {
                    const uint32_t c = (uint32_t)(s.vertexBytes.size() / sizeof(V));
                    s.vertexBytes.insert(s.vertexBytes.end(), s.vertexBytes.begin() + v * sizeof(V),
                                         s.vertexBytes.begin() + (v + 1) * sizeof(V));
                    s.joints.push_back(s.joints[v]);
                    it = copyOf.emplace(v, c).first;
                }
                s.indices[i] = it->second;
                continue;   // a copy is written below, once
            }
            if (v < originalVertices && owner[v] < 0) owner[v] = (int32_t)si;
        }
        // Write the joint bytes of every vertex this submesh now draws (its
        // own and its copies); writing one twice gives the same bytes.
        for (uint32_t i = sm.indexOffset; i < sm.indexOffset + sm.indexCount; ++i) {
            const uint32_t v = s.indices[i];
            uint8_t* jb = s.vertexBytes.data() + (size_t)v * sizeof(V) + offsetof(V, joints);
            for (int k = 0; k < 4; ++k) {
                if (weightOf(v, k) == 0.0f) { jb[k] = 0; continue; }
                const auto pos = std::lower_bound(map.begin(), map.end(), s.joints[v][k]);
                jb[k] = (uint8_t)(pos - map.begin());
            }
        }
    }
    return {};
}

}  // namespace meshcook
