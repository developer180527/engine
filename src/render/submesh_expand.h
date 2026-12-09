#pragma once
// ── expandSubmeshes — one draw per submesh range, for every renderer ────────
//
// The cull produces one draw per ITEM. A multi-material mesh needs one draw
// per range, and each range must carry ITS OWN material in the key: otherwise
// the sort groups by the item's material, submission binds A,B,C per item,
// and neither instancing nor bind dedup can ever apply.
//
// Here rather than in rworld because it reads Mesh: world/ is deliberately
// GPU-free and never dereferences one, which is what makes culling and sorting
// unit-testable. Names no graphics API, so both renderers' opaque passes call
// it (WO-146). The cost is one pass plus one extra radix sort over ~1.7x the
// entries on real content, and ZERO on content without submeshes: that case
// returns the cull's list as-is.
//
// SKINNED items are deliberately NOT expanded. Their bone palette is a
// per-ITEM upload, relied upon to persist across that item's draws (audit R4);
// expanding them scatters their ranges across the sorted list, so other items'
// palettes land in between and each range needs its own re-upload. Expansion
// buys them nothing anyway: skinned draws are not instanced.
#include <vector>

#include "render/mesh.h"
#include "render/render_pipeline.h"     // RenderItem
#include "render/world/draw_sort.h"
#include "render/world/sort_key.h"

// The list to draw: `visible` itself when nothing expands, else `out`, filled
// and sorted (`scratch` is the sort's ping-pong buffer). Both are the caller's,
// reused across frames for their capacity.
inline const std::vector<rworld::VisibleDraw>&
expandSubmeshes(const Span<RenderItem>& items, const std::vector<rworld::VisibleDraw>& visible,
                std::vector<rworld::VisibleDraw>& out, std::vector<rworld::VisibleDraw>& scratch) {
    auto expandable = [](const RenderItem& it) {
        return !it.mesh->submeshes.empty()
            && !(it.boneMatrices != nullptr && it.boneCount > 0);
    };
    bool any = false;
    for (const auto& d : visible)
        if (expandable(items[d.index])) { any = true; break; }
    if (!any) return visible;
    out.clear();
    out.reserve(visible.size() * 2);
    for (const auto& d : visible) {
        const RenderItem& it = items[d.index];
        if (!expandable(it)) { out.push_back(d); continue; }
        // Depth is already quantised in the key; only the material half is
        // rebuilt, so ranges of one mesh sort next to each other and ranges
        // sharing a material sort together across items.
        const uint32_t depth = rworld::depthOf(d.key);
        uint16_t si = 0;
        for (const auto& sub : it.mesh->submeshes) {
            const uint32_t matKey = sub.material.valid() ? sub.material.id : it.matKey;
            rworld::VisibleDraw e;
            e.key = rworld::withOpaqueDepthCode(rworld::opaqueKeyBase(matKey, it.meshKey), depth);
            e.index   = d.index;
            e.submesh = si++;
            out.push_back(e);
        }
    }
    rworld::sortDraws(out, scratch);
    return out;
}
