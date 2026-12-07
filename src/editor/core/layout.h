#pragma once
// ── Laying out a level, without a GUI (WO-126) ──────────────────────────────
// What a front end needs to put things in a scene by pointing at it:
//   - the pointer's ray, from the camera the Scene View was drawn with;
//   - pick: what the ray meets first, a mesh by its bounds or a marker (an
//     entity with no mesh: a light, a spawn point) by a small sphere;
//   - rest: where an entity's origin goes so that it sits on a surface, its
//     bounds touching it along the surface's normal, snapped to the grid;
//   - duplicate: an entity and everything under it, copied beside itself as
//     one undo step, references inside the copy pointing at the copy, and
//     "in a row": move the copy, duplicate again, and the next one lands the
//     same step further on.
// Both front ends draw these; editor_layout_test drives them headless.
#include "components/change_stream.h"
#include "components/demo_grid.h"
#include "components/entity_id_util.h"
#include "components/mesh_renderer.h"
#include "components/name.h"
#include "components/prefab_link.h"
#include "components/transform_hierarchy.h"
#include "core/transform.h"
#include "editor/editor_state.h"
#include "editor/undo_stack.h"
#include "scene/entity_serializer.h"
#include "assets/prefab.h"

#include <flecs.h>

#include <cmath>
#include <functional>
#include <limits>
#include <string>
#include <vector>

namespace lay {

// ── The pointer's ray ───────────────────────────────────────────────────────
struct Ray {
    bx::Vec3 o{0, 0, 0};
    bx::Vec3 d{0, 0, -1};   // unit length
};

// px, py: the pointer in the view's points, from its top left; w, h: the
// view's size. A perspective camera: the ray starts at the eye.
inline Ray pointerRay(const float view[16], const float proj[16], float w, float h, float px, float py) {
    float vp[16], inv[16], invView[16];
    bx::mtxMul(vp, view, proj);
    bx::mtxInverse(inv, vp);
    bx::mtxInverse(invView, view);
    Ray r;
    r.o = {invView[12], invView[13], invView[14]};
    // Any depth inside the frustum is a point on the ray, whichever depth
    // convention the projection has.
    const bx::Vec3 ndc{px / w * 2.0f - 1.0f, 1.0f - py / h * 2.0f, 0.5f};
    r.d = bx::normalize(bx::sub(bx::mulH(ndc, inv), r.o));
    return r;
}

// ── Picking ─────────────────────────────────────────────────────────────────
struct Hit {
    flecs::entity e;          // null: the ground plane
    float         t = 0.0f;   // distance along the ray
    bx::Vec3      point{0, 0, 0};
    bx::Vec3      normal{0, 1, 0};
};

// A mesh's local bounds; false when it has none (not loaded, no geometry).
using BoundsFn = std::function<bool(MeshHandle, bx::Vec3& lo, bx::Vec3& hi)>;

// The radius an entity with no mesh is picked by, in metres.
inline constexpr float kMarkerRadius = 0.3f;

inline bool boundsOf(flecs::entity e, const BoundsFn& bounds, bx::Vec3& lo, bx::Vec3& hi) {
    const MeshRenderer* mr = e.try_get<MeshRenderer>();
    return mr && bounds && bounds(mr->mesh, lo, hi);
}

namespace detail {

inline float at(const bx::Vec3& v, int i) { return i == 0 ? v.x : i == 1 ? v.y : v.z; }

// The ray (in the box's space; d need not be unit) against the box: the
// entering distance and the face's axis and sign. A ray starting inside does
// not hit it, so the inside of a room's shell can be clicked through.
inline bool slab(const bx::Vec3& o, const bx::Vec3& d, const bx::Vec3& lo, const bx::Vec3& hi, float& tOut,
                 int& axis, float& sign) {
    float tmin = -std::numeric_limits<float>::infinity(), tmax = std::numeric_limits<float>::infinity();
    axis = -1;
    for (int i = 0; i < 3; ++i) {
        const float oi = at(o, i), di = at(d, i), l = at(lo, i), h = at(hi, i);
        if (std::fabs(di) < 1e-12f) {
            if (oi < l || oi > h) return false;
            continue;
        }
        float t0 = (l - oi) / di, t1 = (h - oi) / di;
        float s = -1.0f;   // entering through the low face
        if (t0 > t1) { std::swap(t0, t1); s = 1.0f; }
        if (t0 > tmin) { tmin = t0; axis = i; sign = s; }
        tmax = std::min(tmax, t1);
        if (tmin > tmax) return false;
    }
    if (axis < 0 || tmin <= 0.0f) return false;
    tOut = tmin;
    return true;
}

inline bool finite(const float m[16]) {
    for (int i = 0; i < 16; ++i)
        if (!std::isfinite(m[i])) return false;
    return true;
}

}  // namespace detail

// What the ray meets first among the entities a designer sees (those with a
// Name, not the demo grid), leaving out `skip` and everything under it (what
// is being dragged). Null hit.e and false: nothing.
inline bool pick(flecs::world& w, const Ray& ray, const BoundsFn& bounds, Hit& out,
                 flecs::entity skip = flecs::entity{}) {
    out = Hit{};
    out.t = std::numeric_limits<float>::infinity();
    // Gathered first: getWorldMatrix walks parents, and the hit is kept by
    // handle outside the query.
    std::vector<flecs::entity> all;
    w.query_builder<const Transform, const Name>().without<DemoGrid>().build()
        .each([&](flecs::entity e, const Transform&, const Name&) { all.push_back(e); });
    for (flecs::entity e : all) {
        if (skip && (e == skip || isAncestorOf(skip, e))) continue;
        float world[16];
        getWorldMatrix(e, world);
        bx::Vec3 lo{0, 0, 0}, hi{0, 0, 0};
        if (boundsOf(e, bounds, lo, hi)) {
            float inv[16];
            bx::mtxInverse(inv, world);
            if (!detail::finite(inv)) continue;   // a zero scale: nothing to hit
            const bx::Vec3 ol = bx::mul(ray.o, inv), dl = bx::mulXyz0(ray.d, inv);
            float t; int axis; float sign;
            if (!detail::slab(ol, dl, lo, hi, t, axis, sign) || t >= out.t) continue;
            // The face's normal to the world: by the inverse's transpose.
            const float nl[3] = {axis == 0 ? sign : 0.0f, axis == 1 ? sign : 0.0f, axis == 2 ? sign : 0.0f};
            bx::Vec3 n{0, 0, 0};
            n.x = nl[0] * inv[0] + nl[1] * inv[1] + nl[2] * inv[2];
            n.y = nl[0] * inv[4] + nl[1] * inv[5] + nl[2] * inv[6];
            n.z = nl[0] * inv[8] + nl[1] * inv[9] + nl[2] * inv[10];
            out = {e, t, bx::mad(ray.d, t, ray.o), bx::normalize(n)};
        } else {
            const bx::Vec3 c{world[12], world[13], world[14]};
            const bx::Vec3 oc = bx::sub(ray.o, c);
            const float b = bx::dot(oc, ray.d), cc = bx::dot(oc, oc) - kMarkerRadius * kMarkerRadius;
            const float disc = b * b - cc;
            if (disc < 0.0f) continue;
            const float t = -b - std::sqrt(disc);
            if (t <= 0.0f || t >= out.t) continue;
            const bx::Vec3 p = bx::mad(ray.d, t, ray.o);
            out = {e, t, p, bx::normalize(bx::sub(p, c))};
        }
    }
    return out.e.is_valid();
}

// The ground (y = 0) under the pointer, facing up: where something goes when
// the ray meets nothing. False when the ray does not come down to it.
inline bool ground(const Ray& ray, Hit& out) {
    if (ray.d.y > -1e-4f || ray.o.y <= 0.0f) return false;
    const float t = -ray.o.y / ray.d.y;
    out = {flecs::entity{}, t, bx::mad(ray.d, t, ray.o), {0, 1, 0}};
    return true;
}

// pick, else the ground.
inline bool surface(flecs::world& w, const Ray& ray, const BoundsFn& bounds, Hit& out,
                    flecs::entity skip = flecs::entity{}) {
    return pick(w, ray, bounds, out, skip) || ground(ray, out);
}

// ── Resting on a surface ────────────────────────────────────────────────────
// Where the origin goes so that a box (lo..hi, turned by rot and scaled by
// scale) touches the surface at `point` from the side its normal faces.
inline bx::Vec3 restOn(const bx::Vec3& point, const bx::Vec3& normal, const bx::Vec3& lo, const bx::Vec3& hi,
                       const bx::Quaternion& rot, const bx::Vec3& scale) {
    float deepest = std::numeric_limits<float>::infinity();
    for (int i = 0; i < 8; ++i) {
        const bx::Vec3 c{(i & 1) ? hi.x : lo.x, (i & 2) ? hi.y : lo.y, (i & 4) ? hi.z : lo.z};
        const bx::Vec3 wc = bx::mul(bx::mul(c, scale), rot);
        deepest = std::min(deepest, bx::dot(wc, normal));
    }
    return bx::sub(point, bx::mul(normal, deepest));
}

// The point on the grid: each axis but the one the normal mostly faces
// along (the surface's own height stays where it is). step <= 0: unchanged.
inline bx::Vec3 snapToGrid(const bx::Vec3& p, const bx::Vec3& normal, float step) {
    if (step <= 0.0f) return p;
    const float ax = std::fabs(normal.x), ay = std::fabs(normal.y), az = std::fabs(normal.z);
    const int keep = (ax >= ay && ax >= az) ? 0 : (ay >= az ? 1 : 2);
    auto snap = [step](float v) { return std::round(v / step) * step; };
    return {keep == 0 ? p.x : snap(p.x), keep == 1 ? p.y : snap(p.y), keep == 2 ? p.z : snap(p.z)};
}

// Where `e`'s Transform.position goes (in its parent's space) to rest on the
// hit: its own mesh's bounds against the surface, at its world turn and size;
// an entity with no mesh puts its origin on it. gridStep > 0 snaps the point.
inline bx::Vec3 placeOn(flecs::entity e, const Hit& hit, const BoundsFn& bounds, float gridStep) {
    const bx::Vec3 point = snapToGrid(hit.point, hit.normal, gridStep);
    float world[16];
    getWorldMatrix(e, world);
    bx::Vec3 wPos{0, 0, 0}, wScale{1, 1, 1};
    bx::Quaternion wRot{0, 0, 0, 1};
    decomposeMatrix(world, wPos, wRot, wScale);
    bx::Vec3 lo{0, 0, 0}, hi{0, 0, 0}, origin = point;
    if (boundsOf(e, bounds, lo, hi)) origin = restOn(point, hit.normal, lo, hi, wRot, wScale);
    const flecs::entity parent = e.target(flecs::ChildOf);
    if (!parent || !parent.is_alive()) return origin;
    float pw[16], inv[16];
    getWorldMatrix(parent, pw);
    bx::mtxInverse(inv, pw);
    return detail::finite(inv) ? bx::mul(origin, inv) : origin;
}

// ── Names ───────────────────────────────────────────────────────────────────
// `base` with any " (n)" taken off, then the first of base, "base (2)", ...
// that no entity's Name and no flecs name has.
inline std::string uniqueName(flecs::world& w, std::string base) {
    if (const size_t open = base.rfind(" ("); open != std::string::npos && base.back() == ')') {
        const std::string n = base.substr(open + 2, base.size() - open - 3);
        if (!n.empty() && n.find_first_not_of("0123456789") == std::string::npos) base.resize(open);
    }
    std::vector<std::string> taken;
    w.each([&](flecs::entity, const Name& n) {
        if (n.value == base || n.value.rfind(base + " (", 0) == 0) taken.push_back(n.value);
    });
    auto free = [&](const std::string& s) {
        for (const std::string& t : taken)
            if (t == s) return false;
        return !w.lookup(s.c_str());
    };
    if (free(base)) return base;
    for (int i = 2; i < 100000; ++i) {
        std::string c = base + " (" + std::to_string(i) + ")";
        if (free(c)) return c;
    }
    return base;
}

// ── Copy, paste and duplicate ───────────────────────────────────────────────
// A tree, copied (copyTree): `src` and everything under it, saved as the
// scene saves it, with the ids it had. Pasted (pasteTree): made again with new
// ids, the root under the parent the original had (or at the root, if that is
// gone), each child under its copied parent. A reference from inside the tree
// to an entity inside it points at that entity's copy; one to outside it
// points where the original's did. The root gets a name of its own ("Crate
// (2)"). A tree is data, so it can be pasted after its original is deleted
// (Cut), and more than once. Not recorded for undo; outside a query.
struct TreeCopy {
    std::vector<nlohmann::json> saved;   // parents before children
    std::vector<uint64_t> ids;           // each one's id when copied
    std::vector<uint64_t> parents;       // each one's parent's id (the root's: outside the tree)
    std::string rootName;
    bool empty() const { return saved.empty(); }
};

inline TreeCopy copyTree(flecs::world& w, flecs::entity src) {
    TreeCopy t;
    if (!src.is_alive()) return t;
    std::vector<flecs::entity> tree{src};
    for (size_t i = 0; i < tree.size(); ++i)   // parents before children
        tree[i].children([&](flecs::entity c) { tree.push_back(c); });
    // A reference is saved as its target's id: every target needs one.
    assignMissingIds(w);
    for (flecs::entity e : tree) ensureEntityId(e);
    EntitySerde::SerdeContext save;
    save.mode = EntitySerde::SerdeMode::Memory;
    for (flecs::entity e : tree) {
        t.saved.push_back(EntitySerde::saveEntity(e, save));
        t.ids.push_back(EntitySerde::stableIdOf(e));
        const flecs::entity p = e.target(flecs::ChildOf);
        t.parents.push_back(p && p.is_alive() ? EntitySerde::stableIdOf(p) : 0);
    }
    if (const Name* n = src.try_get<Name>()) t.rootName = n->value;
    return t;
}

inline flecs::entity pasteTree(flecs::world& w, const TreeCopy& t) {
    if (t.empty()) return {};
    // Before the copy exists, or its own name is taken by it.
    const std::string name = t.rootName.empty() ? std::string() : uniqueName(w, t.rootName);
    EntityIdIndex index;
    index.build(w);
    std::vector<EntitySerde::SerdeContext::EntityRef> refs;
    EntitySerde::SerdeContext load;
    load.mode = EntitySerde::SerdeMode::Memory;
    load.idIndex = &index;
    load.entityRefs = &refs;
    std::vector<std::pair<uint64_t, flecs::entity>> copies;   // the original's id, its copy
    copies.reserve(t.saved.size());
    for (size_t i = 0; i < t.saved.size(); ++i)
        copies.push_back({t.ids[i], EntitySerde::createEntity(w, t.saved[i], load, EntitySerde::IdPolicy::Generate)});
    // Parents: the root's own, if it is still there; a child's copied one.
    if (t.parents[0])
        if (const auto it = index.map.find(t.parents[0]); it != index.map.end() && it->second.is_alive())
            copies[0].second.add(flecs::ChildOf, it->second);
    for (size_t i = 1; i < copies.size(); ++i)
        for (const auto& [id, c] : copies)
            if (id == t.parents[i]) { copies[i].second.add(flecs::ChildOf, c); break; }
    // References inside the tree go to the copies: the originals' ids, looked
    // up while resolving, now name them.
    for (const auto& [id, c] : copies) index.map[id] = c;
    EntitySerde::resolveEntityRefs(w, load);

    // A prefab's instance copied is an instance of its own: its parts name
    // the copy's root and take the ids that root gives them (assets/prefab.h).
    // A part copied without its instance's root is a plain entity.
    for (const auto& [id, c] : copies) {
        const PrefabPart* part = c.try_get<PrefabPart>();
        if (!part) continue;
        const PrefabPart was = *part;
        flecs::entity newRoot;
        for (const auto& [oid, oc] : copies)
            if (oid == was.root) { newRoot = oc; break; }
        if (!newRoot) {
            c.remove<PrefabPart>();
            c.remove<PrefabInstance>();
            continue;
        }
        const uint64_t rootId = EntitySerde::stableIdOf(newRoot);
        if (c != newRoot) c.set<EntityId>({prefab::partId(rootId, was.source)});
        c.set<PrefabPart>({rootId, was.source});
    }
    const flecs::entity root = copies[0].second;
    if (!name.empty()) root.set<Name>({name});
    return root;
}

// Duplicate: copied and pasted at once.
inline flecs::entity duplicate(flecs::world& w, flecs::entity src) { return pasteTree(w, copyTree(w, src)); }

// Duplicate's memory, for "in a row": the copy made last, where it was put,
// and the step from its original. Duplicating that copy again after it was
// moved puts the next one the same step on from it.
struct DuplicateRow {
    uint64_t copyId = 0;
    bx::Vec3 copyAt{0, 0, 0};    // its position when made
    bx::Vec3 step{0, 0, 0};      // from its original
};

// The editor's Duplicate: the selection's tree, one undo step, the copy
// selected. Nothing while playing or with nothing selected.
inline flecs::entity duplicateSelected(flecs::world& w, EditorState& ed, DuplicateRow& row) {
    const flecs::entity src = ed.selected;
    if (ed.playing() || !src.is_alive()) return {};
    const Transform* st = src.try_get<Transform>();
    const bx::Vec3 from = st ? st->position : bx::Vec3{0, 0, 0};
    // The copy made last, duplicated again: if it was moved since, that move
    // is the step; if not, the step it was made with.
    bx::Vec3 step{0, 0, 0};
    if (row.copyId && EntitySerde::stableIdOf(src) == row.copyId) {
        const bx::Vec3 moved = bx::sub(from, row.copyAt);
        step = bx::length(moved) > 1e-5f ? bx::add(row.step, moved) : row.step;
    }
    const flecs::entity copy = duplicate(w, src);
    if (!copy) return {};
    if (Transform* t = copy.try_get_mut<Transform>()) {
        t->position = bx::add(from, step);
        changes::markChanged<Transform>(copy);
    }
    row.copyId = EntitySerde::stableIdOf(copy);
    row.copyAt = bx::add(from, step);
    row.step = step;
    ed.undoStack.pushEntityAdd(copy, "Duplicate");
    ed.selected = copy;
    ed.sceneDirty = true;
    return copy;
}

}  // namespace lay
